#include "transfer_client.h"

#include "common/crypto.h"

#include <algorithm>
#include <vector>

namespace rdp::client {
namespace {

std::string Utf8FromWide(const std::wstring& text) {
  if (text.empty()) {
    return {};
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return {};
  }
  std::string result(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size,
                      nullptr, nullptr);
  return result;
}

std::wstring WideFromUtf8(const std::string& text) {
  if (text.empty()) {
    return {};
  }
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0);
  if (size <= 0) {
    return {};
  }
  std::wstring result(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size);
  return result;
}

std::wstring FileNameOf(const std::wstring& path) {
  const std::size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

bool ShaEqual(const std::string& left, const std::string& right) {
  if (left.size() != right.size()) {
    return false;
  }
  for (std::size_t i = 0; i < left.size(); ++i) {
    char a = left[i];
    char b = right[i];
    if (a >= 'A' && a <= 'F') {
      a = static_cast<char>(a - 'A' + 'a');
    }
    if (b >= 'A' && b <= 'F') {
      b = static_cast<char>(b - 'A' + 'a');
    }
    if (a != b) {
      return false;
    }
  }
  return true;
}

}  // namespace

TransferClient::TransferClient(SendFrames send, SendRaw send_raw, ProgressCallback progress,
                               ResultCallback result)
    : send_(std::move(send)),
      send_raw_(std::move(send_raw)),
      progress_(std::move(progress)),
      result_(std::move(result)) {}

TransferClient::~TransferClient() { Cleanup(true); }

void TransferClient::Reset() { Cleanup(true); }

bool TransferClient::StartUpload(const std::wstring& local_path, std::wstring* error) {
  if (state_ != State::kIdle) {
    if (error != nullptr) {
      *error = L"已有传输进行中";
    }
    return false;
  }
  const HANDLE file = CreateFileW(local_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    if (error != nullptr) {
      *error = L"无法读取本地文件";
    }
    return false;
  }
  LARGE_INTEGER file_size{};
  if (GetFileSizeEx(file, &file_size) == FALSE || file_size.QuadPart <= 0 ||
      static_cast<std::uint64_t>(file_size.QuadPart) > rdp::transfer::kMaxFileBytes) {
    CloseHandle(file);
    if (error != nullptr) {
      *error = L"文件为空或超过 100 MB";
    }
    return false;
  }
  std::string sha256;
  std::wstring sha_error;
  if (!rdp::crypto::Sha256FileHex(local_path, &sha256, &sha_error)) {
    CloseHandle(file);
    if (error != nullptr) {
      *error = L"计算本地文件 SHA256 失败";
    }
    return false;
  }

  Cleanup(false);
  file_ = file;
  upload_ = true;
  local_path_ = local_path;
  part_path_.clear();
  sha_expected_ = sha256;
  size_ = static_cast<std::uint64_t>(file_size.QuadPart);
  transferred_ = 0;
  total_chunks_ = rdp::transfer::ChunkCount(size_, rdp::transfer::kLegacyChunkBytes);
  next_seq_ = 0;
  last_acked_ = 0;
  start_ms_ = GetTickCount64();
  last_ms_ = start_ms_;

  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("dir", rdp::json::Value(std::string("upload")));
  args.Set("name", rdp::json::Value(Utf8FromWide(FileNameOf(local_path))));
  args.Set("size", rdp::json::Value(static_cast<double>(size_)));
  args.Set("sha256", rdp::json::Value(sha256));
  if (!SendJson("transfer_begin", args, 10000, error)) {
    Cleanup(false);
    return false;
  }
  state_ = State::kBegin;
  ReportProgress();
  return true;
}

bool TransferClient::StartDownload(const std::wstring& remote_path, const std::wstring& local_path,
                                   std::wstring* error) {
  if (state_ != State::kIdle) {
    if (error != nullptr) {
      *error = L"已有传输进行中";
    }
    return false;
  }
  Cleanup(true);
  const std::wstring part = local_path + L".part";
  const HANDLE file = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    if (error != nullptr) {
      *error = L"无法创建本地临时文件";
    }
    return false;
  }

  file_ = file;
  upload_ = false;
  local_path_ = local_path;
  part_path_ = part;
  size_ = 0;
  transferred_ = 0;
  total_chunks_ = 0;
  next_seq_ = 0;
  last_acked_ = 0;
  start_ms_ = GetTickCount64();
  last_ms_ = start_ms_;

  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("dir", rdp::json::Value(std::string("download")));
  args.Set("path", rdp::json::Value(Utf8FromWide(remote_path)));
  if (!SendJson("transfer_begin", args, 10000, error)) {
    Cleanup(true);
    return false;
  }
  state_ = State::kBegin;
  ReportProgress();
  return true;
}

void TransferClient::Cancel() {
  if (state_ == State::kIdle) {
    return;
  }
  SendCancelCommand();
  Cleanup(true);
  Finish(false, L"已取消传输");
}

void TransferClient::OnFrame(const std::string& frame) {
  if (frame.rfind("RDT1A|", 0) == 0) {
    rdp::transfer::Ack ack;
    if (rdp::transfer::ParseAck(frame, &ack)) {
      HandleAck(ack);
    }
    return;
  }
  if (frame.rfind("RDT1E|", 0) == 0) {
    rdp::transfer::End end;
    if (rdp::transfer::ParseEnd(frame, &end)) {
      HandleEnd(end);
    }
    return;
  }
  if (rdp::transfer::IsTransferMessage(frame)) {
    rdp::transfer::Data data;
    if (rdp::transfer::ParseData(frame, &data)) {
      HandleData(data);
    }
    return;
  }

  std::uint32_t msg_id = 0;
  std::string payload;
  if (assembler_.AddFrame(frame, &msg_id, &payload, nullptr)) {
    HandleJson(payload);
  }
}

void TransferClient::OnTick(std::uint64_t now_ms) {
  if (state_ == State::kIdle) {
    return;
  }
  if (pending_id_ != 0 && deadline_ms_ != 0 && now_ms > deadline_ms_) {
    Cleanup(true);
    Finish(false, L"E_TIMEOUT：指令超时");
    return;
  }
  if ((state_ == State::kUpload || state_ == State::kDownload) && now_ms > last_ms_ &&
      now_ms - last_ms_ > rdp::transfer::kChunkTimeoutMs) {
    SendCancelCommand();
    Cleanup(true);
    Finish(false, L"E_TIMEOUT：传输超时");
    return;
  }
  if (now_ms > start_ms_ && now_ms - start_ms_ > rdp::transfer::kTransferTimeoutMs) {
    SendCancelCommand();
    Cleanup(true);
    Finish(false, L"E_TIMEOUT：传输超时");
  }
}

bool TransferClient::SendJson(const std::string& cmd, const rdp::json::Value& args,
                              std::uint64_t timeout_ms, std::wstring* error) {
  if (pending_id_ != 0) {
    if (error != nullptr) {
      *error = L"上一条传输指令尚未完成";
    }
    return false;
  }
  const std::uint32_t id = next_id_++;
  rdp::json::Value root = rdp::json::Value::Object();
  root.Set("v", rdp::json::Value(1.0));
  root.Set("id", rdp::json::Value(static_cast<double>(id)));
  root.Set("cmd", rdp::json::Value(cmd));
  root.Set("args", args);

  std::vector<std::string> frames;
  std::string encode_error;
  if (!rdp::channel::EncodeFrames(id, rdp::json::Serialize(root), &frames, &encode_error) ||
      !send_(frames, error)) {
    if (error != nullptr && error->empty()) {
      *error = L"发送传输指令失败";
    }
    return false;
  }
  pending_id_ = id;
  deadline_ms_ = GetTickCount64() + timeout_ms;
  return true;
}

void TransferClient::SendUploadWindow() {
  if (state_ != State::kUpload || file_ == INVALID_HANDLE_VALUE) {
    return;
  }
  std::vector<char> buffer(chunk_bytes_);
  while (next_seq_ < total_chunks_ &&
         next_seq_ - last_acked_ < rdp::transfer::kWindowChunks) {
    const std::uint64_t remaining = size_ - transferred_;
    const DWORD want =
        static_cast<DWORD>((std::min)(remaining, static_cast<std::uint64_t>(chunk_bytes_)));
    DWORD read = 0;
    if (ReadFile(file_, buffer.data(), want, &read, nullptr) == FALSE || read != want) {
      SendCancelCommand();
      Cleanup(false);
      Finish(false, L"读取本地文件失败");
      return;
    }
    const std::string message = rdp::transfer::EncodeData(
        xfer_, next_seq_, total_chunks_, std::string(buffer.data(), read));
    if (!send_raw_ || !send_raw_(message, nullptr)) {
      SendCancelCommand();
      Cleanup(false);
      Finish(false, L"发送传输数据失败");
      return;
    }
    transferred_ += read;
    ++next_seq_;
    last_ms_ = GetTickCount64();
    ReportProgress();
  }
}

void TransferClient::SendEndCommand() {
  state_ = State::kEnd;
  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("xfer", rdp::json::Value(static_cast<double>(xfer_)));
  std::wstring error;
  if (!SendJson("transfer_end", args, 15000, &error)) {
    Cleanup(true);
    Finish(false, error.empty() ? L"发送收尾指令失败" : error);
  }
}

void TransferClient::SendCancelCommand() {
  if (xfer_ == 0) {
    return;
  }
  const std::uint32_t id = next_id_++;
  rdp::json::Value root = rdp::json::Value::Object();
  root.Set("v", rdp::json::Value(1.0));
  root.Set("id", rdp::json::Value(static_cast<double>(id)));
  root.Set("cmd", rdp::json::Value(std::string("transfer_cancel")));
  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("xfer", rdp::json::Value(static_cast<double>(xfer_)));
  root.Set("args", args);
  std::vector<std::string> frames;
  std::string encode_error;
  if (rdp::channel::EncodeFrames(id, rdp::json::Serialize(root), &frames, &encode_error)) {
    send_(frames, nullptr);
  }
}

void TransferClient::HandleJson(const std::string& payload) {
  rdp::json::Value root;
  if (!rdp::json::Parse(payload, &root) || !root.is_object()) {
    return;
  }
  const double id_number = root.GetNumber("id");
  if (pending_id_ == 0 || static_cast<std::uint32_t>(id_number) != pending_id_) {
    return;
  }
  pending_id_ = 0;
  deadline_ms_ = 0;
  const bool ok = root.GetBool("ok");
  const std::string code = root.GetString("code");
  const std::string message = root.GetString("message");
  const rdp::json::Value* data = root.Find("data");

  if (state_ == State::kBegin) {
    if (!ok || data == nullptr) {
      Cleanup(true);
      Finish(false, WideFromUtf8(code.empty() ? "E_INTERNAL" : code) + L"：" +
                        WideFromUtf8(message));
      return;
    }
    xfer_ = static_cast<std::uint32_t>(data->GetNumber("xfer"));
    const double chunk = data->GetNumber("chunk");
    chunk_bytes_ = chunk >= 256 ? static_cast<std::size_t>(chunk)
                                : rdp::transfer::kSmallChunkBytes;
    total_chunks_ = static_cast<std::uint32_t>(data->GetNumber("total"));
    next_seq_ = 0;
    last_acked_ = 0;
    last_ms_ = GetTickCount64();
    if (upload_) {
      state_ = State::kUpload;
      SendUploadWindow();
      return;
    }
    size_ = static_cast<std::uint64_t>(data->GetNumber("size"));
    sha_expected_ = data->GetString("sha256");
    remote_name_utf8_ = data->GetString("name");
    state_ = State::kDownload;
    ReportProgress();
    return;
  }

  if (state_ == State::kEnd) {
    if (!ok) {
      Cleanup(true);
      Finish(false, WideFromUtf8(code.empty() ? "E_INTERNAL" : code) + L"：" +
                        WideFromUtf8(message));
      return;
    }
    const std::wstring name = FileNameOf(local_path_);
    const std::uint64_t size = size_;
    if (!upload_ && !part_path_.empty()) {
      if (MoveFileExW(part_path_.c_str(), local_path_.c_str(), MOVEFILE_REPLACE_EXISTING) ==
          FALSE) {
        Cleanup(true);
        Finish(false, L"E_IO：保存本地文件失败");
        return;
      }
    }
    Cleanup(false);
    Finish(true, (upload_ ? L"上传完成：" : L"取回完成：") + name + L"（" +
                     std::to_wstring(size) + L" 字节）");
    return;
  }
}

void TransferClient::HandleData(const rdp::transfer::Data& data) {
  if (state_ != State::kDownload || data.xfer != xfer_ || data.seq != next_seq_) {
    return;
  }
  if (data.data.empty() || data.data.size() > chunk_bytes_ ||
      transferred_ + data.data.size() > size_) {
    Cleanup(true);
    Finish(false, L"E_SIZE：传输数据异常");
    return;
  }
  DWORD written = 0;
  if (WriteFile(file_, data.data.data(), static_cast<DWORD>(data.data.size()), &written, nullptr) ==
          FALSE ||
      written != data.data.size()) {
    Cleanup(true);
    Finish(false, L"E_IO：写入本地文件失败");
    return;
  }
  transferred_ += data.data.size();
  ++next_seq_;
  last_ms_ = GetTickCount64();
  if (next_seq_ % rdp::transfer::kWindowChunks == 0 || next_seq_ == total_chunks_) {
    if (send_raw_) {
      send_raw_(rdp::transfer::EncodeAck(xfer_, next_seq_), nullptr);
    }
  }
  ReportProgress();
}

void TransferClient::HandleAck(const rdp::transfer::Ack& ack) {
  if (state_ != State::kUpload || ack.xfer != xfer_) {
    return;
  }
  const std::uint32_t next = (std::min)(ack.next_seq, total_chunks_);
  if (next <= last_acked_) {
    return;
  }
  last_acked_ = next;
  last_ms_ = GetTickCount64();
  if (next_seq_ == total_chunks_) {
    SendEndCommand();
    return;
  }
  SendUploadWindow();
}

void TransferClient::HandleEnd(const rdp::transfer::End& end) {
  if (state_ != State::kDownload || end.xfer != xfer_) {
    return;
  }
  if (!end.ok) {
    Cleanup(true);
    Finish(false, WideFromUtf8(end.code.empty() ? "E_INTERNAL" : end.code) + L"：传输失败");
    return;
  }
  if (file_ != INVALID_HANDLE_VALUE) {
    CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
  }
  std::string actual;
  std::wstring error;
  if (!rdp::crypto::Sha256FileHex(part_path_, &actual, &error)) {
    Cleanup(true);
    Finish(false, L"E_IO：校验本地文件失败");
    return;
  }
  const std::string& expected = end.sha256.empty() ? sha_expected_ : end.sha256;
  if (!ShaEqual(actual, expected)) {
    Cleanup(true);
    Finish(false, L"E_HASH：SHA256 不匹配，文件已删除");
    return;
  }
  SendEndCommand();
}

void TransferClient::ReportProgress() {
  if (!progress_) {
    return;
  }
  const std::uint64_t percent_value =
      size_ > 0 ? (std::min)(static_cast<std::uint64_t>(100), transferred_ * 100 / size_) : 0;
  const int percent = static_cast<int>(percent_value);
  const std::wstring text = (upload_ ? L"上传 " : L"取回 ") + std::to_wstring(percent) + L"%";
  progress_(text, percent);
}

void TransferClient::Finish(bool ok, const std::wstring& message) {
  state_ = State::kIdle;
  pending_id_ = 0;
  deadline_ms_ = 0;
  if (result_) {
    result_(ok, message);
  }
}

void TransferClient::Cleanup(bool delete_partial) {
  if (file_ != INVALID_HANDLE_VALUE) {
    CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
  }
  if (delete_partial && !part_path_.empty()) {
    DeleteFileW(part_path_.c_str());
  }
  xfer_ = 0;
  size_ = 0;
  transferred_ = 0;
  total_chunks_ = 0;
  next_seq_ = 0;
  last_acked_ = 0;
  sha_expected_.clear();
  remote_name_utf8_.clear();
  local_path_.clear();
  part_path_.clear();
  start_ms_ = 0;
  last_ms_ = 0;
  pending_id_ = 0;
  deadline_ms_ = 0;
}

}  // namespace rdp::client
