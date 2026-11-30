#include "transfer_server.h"

#include "common/crypto.h"
#include "tool_manager.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace rdp::server {
namespace {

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

bool IsHex64(const std::string& text) {
  if (text.size() != 64) {
    return false;
  }
  for (const char c : text) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
      return false;
    }
  }
  return true;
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

std::wstring FileNameOf(const std::wstring& path) {
  const std::size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

}  // namespace

TransferServer::TransferServer(Reply reply, SendRaw send, BusyQuery command_busy)
    : reply_(std::move(reply)), send_(std::move(send)), command_busy_(std::move(command_busy)) {}

TransferServer::~TransferServer() { Abort(); }

std::size_t TransferServer::ChunkBytes() const {
  return legacy_ ? rdp::transfer::kLegacyChunkBytes : rdp::transfer::kSmallChunkBytes;
}

bool TransferServer::HandleCommand(long attendee_id, const rdp::command::Request& request) {
  reply_attendee_ = attendee_id;
  if (request.cmd == "transfer_begin") {
    const std::string direction = request.args.GetString("dir");
    if (direction == "upload") {
      return BeginUpload(attendee_id, request);
    }
    if (direction == "download") {
      return BeginDownload(attendee_id, request);
    }
    ReplyJson(request.id, false, "E_ARG", "dir 参数非法", rdp::json::Value::Object());
    return true;
  }
  if (request.cmd == "transfer_end") {
    if (state_ == State::kReceiving) {
      return EndUpload(attendee_id, request);
    }
    if (state_ == State::kWaitEnd) {
      return EndDownload(attendee_id, request);
    }
    ReplyJson(request.id, false, "E_ARG", "当前没有可收尾的传输", rdp::json::Value::Object());
    return true;
  }
  if (request.cmd == "transfer_cancel") {
    return Cancel(attendee_id, request);
  }
  return false;
}

bool TransferServer::BeginUpload(long attendee_id, const rdp::command::Request& request) {
  if (state_ != State::kIdle || (command_busy_ && command_busy_())) {
    ReplyJson(request.id, false, "E_BUSY", "已有下载/执行或传输任务", rdp::json::Value::Object());
    return true;
  }
  const std::string name = request.args.GetString("name");
  const std::string sha256 = request.args.GetString("sha256");
  const double size_number = request.args.GetNumber("size");
  if (!std::isfinite(size_number) || size_number < 1 || std::floor(size_number) != size_number ||
      size_number > static_cast<double>(rdp::transfer::kMaxFileBytes)) {
    ReplyJson(request.id, false, "E_TOOBIG", "文件大小非法或超过 100 MB",
              rdp::json::Value::Object());
    return true;
  }
  const std::wstring wide_name = WideFromUtf8(name);
  if (wide_name.empty() || !rdp::transfer::IsSafeFileName(wide_name)) {
    ReplyJson(request.id, false, "E_PATH", "文件名非法", rdp::json::Value::Object());
    return true;
  }
  if (!IsHex64(sha256)) {
    ReplyJson(request.id, false, "E_ARG", "sha256 非法", rdp::json::Value::Object());
    return true;
  }
  std::wstring error;
  if (!EnsureTransferDirectory(&error)) {
    ReplyJson(request.id, false, "E_IO", Utf8FromWide(error), rdp::json::Value::Object());
    return true;
  }

  const std::wstring directory = TransferDirectory();
  final_path_ = directory + L"\\" + wide_name;
  temp_path_ = final_path_ + L".part";
  const HANDLE file =
      CreateFileW(temp_path_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    ReplyJson(request.id, false, "E_IO", "无法创建被控端文件", rdp::json::Value::Object());
    return true;
  }

  file_ = file;
  state_ = State::kReceiving;
  xfer_id_ = next_xfer_id_++;
  attendee_id_ = attendee_id;
  begin_msg_id_ = request.id;
  name_utf8_ = name;
  sha_expected_ = sha256;
  size_ = static_cast<std::uint64_t>(size_number);
  transferred_ = 0;
  total_chunks_ = rdp::transfer::ChunkCount(size_, ChunkBytes());
  next_seq_ = 0;
  last_acked_ = 0;
  start_ms_ = GetTickCount64();
  last_ms_ = start_ms_;

  rdp::json::Value data = rdp::json::Value::Object();
  data.Set("xfer", rdp::json::Value(static_cast<double>(xfer_id_)));
  data.Set("chunk", rdp::json::Value(static_cast<double>(ChunkBytes())));
  data.Set("total", rdp::json::Value(static_cast<double>(total_chunks_)));
  ReplyJson(request.id, true, "OK", "开始上传", data);
  return true;
}

bool TransferServer::BeginDownload(long attendee_id, const rdp::command::Request& request) {
  if (state_ != State::kIdle || (command_busy_ && command_busy_())) {
    ReplyJson(request.id, false, "E_BUSY", "已有下载/执行或传输任务", rdp::json::Value::Object());
    return true;
  }
  const std::string path = request.args.GetString("path");
  std::wstring canonical;
  std::wstring error;
  if (!ResolveRetrievePath(WideFromUtf8(path), &canonical, &error)) {
    const bool missing = error == L"文件不存在";
    ReplyJson(request.id, false, missing ? "E_NOTFOUND" : "E_PATH", Utf8FromWide(error),
              rdp::json::Value::Object());
    return true;
  }

  const HANDLE file =
      CreateFileW(canonical.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    ReplyJson(request.id, false, "E_IO", "无法读取被控端文件", rdp::json::Value::Object());
    return true;
  }
  LARGE_INTEGER file_size{};
  if (GetFileSizeEx(file, &file_size) == FALSE || file_size.QuadPart <= 0 ||
      static_cast<std::uint64_t>(file_size.QuadPart) > rdp::transfer::kMaxFileBytes) {
    CloseHandle(file);
    ReplyJson(request.id, false, "E_TOOBIG", "文件为空或超过 100 MB",
              rdp::json::Value::Object());
    return true;
  }
  std::string sha256;
  if (!rdp::crypto::Sha256FileHex(canonical, &sha256, &error)) {
    CloseHandle(file);
    ReplyJson(request.id, false, "E_IO", "校验被控端文件失败", rdp::json::Value::Object());
    return true;
  }

  file_ = file;
  state_ = State::kSending;
  xfer_id_ = next_xfer_id_++;
  attendee_id_ = attendee_id;
  begin_msg_id_ = request.id;
  name_utf8_ = Utf8FromWide(FileNameOf(canonical));
  sha_expected_ = sha256;
  size_ = static_cast<std::uint64_t>(file_size.QuadPart);
  transferred_ = 0;
  total_chunks_ = rdp::transfer::ChunkCount(size_, ChunkBytes());
  next_seq_ = 0;
  last_acked_ = 0;
  start_ms_ = GetTickCount64();
  last_ms_ = start_ms_;

  rdp::json::Value data = rdp::json::Value::Object();
  data.Set("xfer", rdp::json::Value(static_cast<double>(xfer_id_)));
  data.Set("size", rdp::json::Value(static_cast<double>(size_)));
  data.Set("sha256", rdp::json::Value(sha_expected_));
  data.Set("chunk", rdp::json::Value(static_cast<double>(ChunkBytes())));
  data.Set("total", rdp::json::Value(static_cast<double>(total_chunks_)));
  data.Set("name", rdp::json::Value(name_utf8_));
  ReplyJson(request.id, true, "OK", "开始取回", data);
  SendWindow();
  return true;
}

bool TransferServer::EndUpload(long attendee_id, const rdp::command::Request& request) {
  if (attendee_id != attendee_id_ || state_ != State::kReceiving) {
    ReplyJson(request.id, false, "E_ARG", "传输状态不匹配", rdp::json::Value::Object());
    return true;
  }
  const double xfer = request.args.GetNumber("xfer");
  if (xfer > 0 && static_cast<std::uint32_t>(xfer) != xfer_id_) {
    ReplyJson(request.id, false, "E_ARG", "xfer 不匹配", rdp::json::Value::Object());
    return true;
  }
  if (transferred_ != size_ || next_seq_ != total_chunks_) {
    Reset(true);
    ReplyJson(request.id, false, "E_IO", "上传数据不完整", rdp::json::Value::Object());
    return true;
  }

  if (file_ != INVALID_HANDLE_VALUE) {
    CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
  }
  std::string actual;
  std::wstring error;
  if (!rdp::crypto::Sha256FileHex(temp_path_, &actual, &error)) {
    Reset(true);
    ReplyJson(request.id, false, "E_IO", "校验上传文件失败", rdp::json::Value::Object());
    return true;
  }
  if (!ShaEqual(actual, sha_expected_)) {
    AppendAudit("upload", "E_HASH", FileNameOf(final_path_), size_, 0,
                GetTickCount64() - start_ms_);
    Reset(true);
    ReplyJson(request.id, false, "E_HASH", "SHA256 不匹配，文件已删除",
              rdp::json::Value::Object());
    return true;
  }
  if (MoveFileExW(temp_path_.c_str(), final_path_.c_str(), MOVEFILE_REPLACE_EXISTING) == FALSE) {
    Reset(true);
    ReplyJson(request.id, false, "E_IO", "保存上传文件失败", rdp::json::Value::Object());
    return true;
  }

  rdp::json::Value data = rdp::json::Value::Object();
  data.Set("path", rdp::json::Value(Utf8FromWide(final_path_)));
  data.Set("size", rdp::json::Value(static_cast<double>(size_)));
  data.Set("sha256", rdp::json::Value(actual));
  data.Set("elapsed_ms", rdp::json::Value(static_cast<double>(GetTickCount64() - start_ms_)));
  AppendAudit("upload", "OK", FileNameOf(final_path_), size_, 0, GetTickCount64() - start_ms_);
  Reset(false);
  ReplyJson(request.id, true, "OK", "上传完成", data);
  return true;
}

bool TransferServer::EndDownload(long attendee_id, const rdp::command::Request& request) {
  if (attendee_id != attendee_id_ || state_ != State::kWaitEnd) {
    ReplyJson(request.id, false, "E_ARG", "传输状态不匹配", rdp::json::Value::Object());
    return true;
  }
  rdp::json::Value data = rdp::json::Value::Object();
  data.Set("size", rdp::json::Value(static_cast<double>(size_)));
  data.Set("sha256", rdp::json::Value(sha_expected_));
  data.Set("elapsed_ms", rdp::json::Value(static_cast<double>(GetTickCount64() - start_ms_)));
  AppendAudit("retrieve", "OK", WideFromUtf8(name_utf8_), size_, 0,
              GetTickCount64() - start_ms_);
  Reset(false);
  ReplyJson(request.id, true, "OK", "取回完成", data);
  return true;
}

bool TransferServer::Cancel(long attendee_id, const rdp::command::Request& request) {
  if (state_ == State::kIdle) {
    ReplyJson(request.id, false, "E_CANCELLED", "当前没有传输任务",
              rdp::json::Value::Object());
    return true;
  }
  const double xfer = request.args.GetNumber("xfer");
  if (xfer > 0 && static_cast<std::uint32_t>(xfer) != xfer_id_) {
    ReplyJson(request.id, false, "E_ARG", "xfer 不匹配", rdp::json::Value::Object());
    return true;
  }
  const bool was_upload = state_ == State::kReceiving;
  const std::wstring name = WideFromUtf8(name_utf8_);
  SendEnd(false, "E_CANCELLED");
  AppendAudit(was_upload ? "upload" : "retrieve", "E_CANCELLED", name, size_, 0,
              GetTickCount64() - start_ms_);
  Reset(true);
  ReplyJson(request.id, false, "E_CANCELLED", "已取消传输", rdp::json::Value::Object());
  (void)attendee_id;
  return true;
}

void TransferServer::HandleFrame(long attendee_id, const std::string& message) {
  if (message.rfind("RDT1A|", 0) == 0) {
    rdp::transfer::Ack ack;
    if (rdp::transfer::ParseAck(message, &ack)) {
      HandleAck(attendee_id, ack);
    }
    return;
  }
  if (message.rfind("RDT1E|", 0) == 0) {
    return;
  }
  rdp::transfer::Data data;
  if (rdp::transfer::ParseData(message, &data)) {
    HandleData(attendee_id, data);
  }
}

void TransferServer::HandleData(long attendee_id, const rdp::transfer::Data& data) {
  if (state_ != State::kReceiving || file_ == INVALID_HANDLE_VALUE ||
      attendee_id != attendee_id_) {
    return;
  }
  if (data.xfer != xfer_id_ || data.seq != next_seq_) {
    return;
  }
  if (data.data.empty() || data.data.size() > ChunkBytes() ||
      transferred_ + data.data.size() > size_) {
    AppendAudit("upload", "E_SIZE", WideFromUtf8(name_utf8_), size_, 0,
                GetTickCount64() - start_ms_);
    SendEnd(false, "E_SIZE");
    Reset(true);
    return;
  }
  DWORD written = 0;
  if (WriteFile(file_, data.data.data(), static_cast<DWORD>(data.data.size()), &written, nullptr) ==
          FALSE ||
      written != data.data.size()) {
    AppendAudit("upload", "E_IO", WideFromUtf8(name_utf8_), transferred_, 0,
                GetTickCount64() - start_ms_);
    SendEnd(false, "E_IO");
    Reset(true);
    return;
  }
  transferred_ += data.data.size();
  ++next_seq_;
  last_ms_ = GetTickCount64();
  if (next_seq_ % rdp::transfer::kWindowChunks == 0 || next_seq_ == total_chunks_) {
    if (send_) {
      std::wstring error;
      send_(attendee_id_, rdp::transfer::EncodeAck(xfer_id_, next_seq_), &error);
    }
  }
}

void TransferServer::HandleAck(long attendee_id, const rdp::transfer::Ack& ack) {
  if (state_ != State::kSending || ack.xfer != xfer_id_ || attendee_id != attendee_id_) {
    return;
  }
  const std::uint32_t next = (std::min)(ack.next_seq, total_chunks_);
  if (next <= last_acked_) {
    return;
  }
  last_acked_ = next;
  last_ms_ = GetTickCount64();
  SendWindow();
}

void TransferServer::SendWindow() {
  if (state_ != State::kSending || file_ == INVALID_HANDLE_VALUE) {
    return;
  }
  const std::size_t chunk = ChunkBytes();
  std::vector<char> buffer(chunk);
  while (next_seq_ < total_chunks_ && next_seq_ - last_acked_ < rdp::transfer::kWindowChunks) {
    const std::uint64_t remaining = size_ - transferred_;
    const DWORD want = static_cast<DWORD>(std::min<std::uint64_t>(remaining, chunk));
    DWORD read = 0;
    if (ReadFile(file_, buffer.data(), want, &read, nullptr) == FALSE || read != want) {
      AppendAudit("retrieve", "E_IO", WideFromUtf8(name_utf8_), transferred_, 0,
                  GetTickCount64() - start_ms_);
      SendEnd(false, "E_IO");
      Reset(false);
      return;
    }
    const std::string message = rdp::transfer::EncodeData(
        xfer_id_, next_seq_, total_chunks_, std::string(buffer.data(), read));
    if (!send_ || !send_(attendee_id_, message, nullptr)) {
      SendEnd(false, "E_NET");
      Reset(false);
      return;
    }
    transferred_ += read;
    ++next_seq_;
    last_ms_ = GetTickCount64();
  }
  if (next_seq_ == total_chunks_) {
    if (file_ != INVALID_HANDLE_VALUE) {
      CloseHandle(file_);
      file_ = INVALID_HANDLE_VALUE;
    }
    SendEnd(true, "OK");
    state_ = State::kWaitEnd;
  }
}

void TransferServer::SendEnd(bool ok, const std::string& code) {
  if (send_) {
    send_(attendee_id_, rdp::transfer::EncodeEnd(xfer_id_, ok, code, sha_expected_), nullptr);
  }
}

void TransferServer::OnTick(std::uint64_t now_ms) {
  if (state_ == State::kIdle) {
    return;
  }
  const bool chunk_timeout = now_ms > last_ms_ && now_ms - last_ms_ > rdp::transfer::kChunkTimeoutMs;
  const bool overall_timeout =
      now_ms > start_ms_ && now_ms - start_ms_ > rdp::transfer::kTransferTimeoutMs;
  if (!chunk_timeout && !overall_timeout) {
    return;
  }
  const bool was_upload = state_ == State::kReceiving;
  const std::wstring name = WideFromUtf8(name_utf8_);
  SendEnd(false, "E_TIMEOUT");
  AppendAudit(was_upload ? "upload" : "retrieve", "E_TIMEOUT", name, size_, 0,
              GetTickCount64() - start_ms_);
  Reset(true);
}

void TransferServer::Abort() {
  if (state_ == State::kIdle) {
    return;
  }
  Reset(true);
}

bool TransferServer::AbortFor(long attendee_id) {
  if (state_ == State::kIdle || attendee_id != attendee_id_) {
    return false;
  }
  const bool was_upload = state_ == State::kReceiving;
  AppendAudit(was_upload ? "upload" : "retrieve", "E_DISCONNECTED",
              WideFromUtf8(name_utf8_), size_, 0, GetTickCount64() - start_ms_);
  Reset(true);
  return true;
}

void TransferServer::Reset(bool delete_partial) {
  if (file_ != INVALID_HANDLE_VALUE) {
    CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
  }
  if (delete_partial && !temp_path_.empty()) {
    DeleteFileW(temp_path_.c_str());
  }
  state_ = State::kIdle;
  xfer_id_ = 0;
  attendee_id_ = -1;
  begin_msg_id_ = 0;
  name_utf8_.clear();
  sha_expected_.clear();
  temp_path_.clear();
  final_path_.clear();
  size_ = 0;
  transferred_ = 0;
  total_chunks_ = 0;
  next_seq_ = 0;
  last_acked_ = 0;
  start_ms_ = 0;
  last_ms_ = 0;
}

void TransferServer::ReplyJson(std::uint32_t msg_id, bool ok, const std::string& code,
                               const std::string& message, const rdp::json::Value& data) {
  if (reply_) {
    reply_(reply_attendee_, msg_id,
           rdp::command::MakeResponse(msg_id, ok, code, message, data));
  }
}

}  // namespace rdp::server
