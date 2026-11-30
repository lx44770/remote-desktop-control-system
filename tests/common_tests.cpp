#include "common/app_config.h"
#include "common/autostart.h"
#include "common/backup_archive.h"
#include "common/channel_codec.h"
#include "common/command.h"
#include "common/config.h"
#include "common/crypto.h"
#include "common/invitation.h"
#include "common/json.h"
#include "common/monitor_info.h"
#include "common/net_util.h"
#include "common/protocol.h"
#include "common/r4_protocol.h"
#include "common/relay_session.h"
#include "common/shell_commands.h"
#include "common/transfer_protocol.h"
#include "common/ui_theme.h"
#include "client/command_client.h"
#include "server/backup.h"
#include "server/command_server.h"
#include "server/debug_helper.h"
#include "server/downloader.h"
#include "server/shell_runner.h"
#include "server/snapshot.h"
#include "server/tool_manager.h"
#include "server/transfer_server.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <shlobj.h>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool condition, const char* expression, int line) {
  if (!condition) {
    std::cerr << "FAIL line " << line << ": " << expression << "\n";
    ++g_failures;
  }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

void TestKeyValidation() {
  CHECK(rdp::protocol::IsValidKey("a"));
  CHECK(rdp::protocol::IsValidKey("A1_-"));
  CHECK(rdp::protocol::IsValidKey(std::string(64, 'x')));
  CHECK(!rdp::protocol::IsValidKey(""));
  CHECK(!rdp::protocol::IsValidKey(std::string(65, 'x')));
  CHECK(!rdp::protocol::IsValidKey("bad key"));
  CHECK(!rdp::protocol::IsValidKey("bad\nkey"));
  CHECK(!rdp::protocol::IsValidKey("中文"));
}

void TestParseRegisterConnect() {
  rdp::protocol::Message message;

  CHECK(rdp::protocol::ParseLine("REGISTER abc123", &message));
  CHECK(message.type == rdp::protocol::MessageType::kRegister);
  CHECK(message.key == "abc123");

  CHECK(rdp::protocol::ParseLine("CONNECT key-1\r\n", &message));
  CHECK(message.type == rdp::protocol::MessageType::kConnect);
  CHECK(message.key == "key-1");

  CHECK(!rdp::protocol::ParseLine("REGISTER", &message));
  CHECK(!rdp::protocol::ParseLine("REGISTER ", &message));
  CHECK(!rdp::protocol::ParseLine("REGISTER bad key", &message));
  CHECK(!rdp::protocol::ParseLine("REGISTER abc extra", &message));
}

void TestParseSimple() {
  rdp::protocol::Message message;

  CHECK(rdp::protocol::ParseLine("PAIR", &message));
  CHECK(message.type == rdp::protocol::MessageType::kPair);

  CHECK(rdp::protocol::ParseLine("READY", &message));
  CHECK(message.type == rdp::protocol::MessageType::kReady);

  CHECK(rdp::protocol::ParseLine("ACK\r", &message));
  CHECK(message.type == rdp::protocol::MessageType::kAck);

  CHECK(!rdp::protocol::ParseLine("PAIR now", &message));
  CHECK(!rdp::protocol::ParseLine("READY 1", &message));
  CHECK(!rdp::protocol::ParseLine("ACK 1", &message));
  CHECK(!rdp::protocol::ParseLine("", &message));
  CHECK(!rdp::protocol::ParseLine("UNKNOWN", &message));
}

void TestParseAttach() {
  rdp::protocol::Message message;

  CHECK(rdp::protocol::ParseLine("ATTACH key-1 3", &message));
  CHECK(message.type == rdp::protocol::MessageType::kAttach);
  CHECK(message.key == "key-1");
  CHECK(message.viewer_id == 3);

  CHECK(rdp::protocol::ParseLine("ATTACH abc 4294967295\r\n", &message));
  CHECK(message.viewer_id == 4294967295u);

  CHECK(!rdp::protocol::ParseLine("ATTACH key-1", &message));
  CHECK(!rdp::protocol::ParseLine("ATTACH key-1 0", &message));
  CHECK(!rdp::protocol::ParseLine("ATTACH key-1 -1", &message));
  CHECK(!rdp::protocol::ParseLine("ATTACH key-1 abc", &message));
  CHECK(!rdp::protocol::ParseLine("ATTACH bad key 3", &message));
  CHECK(!rdp::protocol::ParseLine("ATTACH key-1 4294967296", &message));
  CHECK(!rdp::protocol::ParseLine("ATTACH key-1 3 extra", &message));
}

void TestParseError() {
  rdp::protocol::Message message;

  CHECK(rdp::protocol::ParseLine("ERR 404 NO_PEER", &message));
  CHECK(message.type == rdp::protocol::MessageType::kError);
  CHECK(message.error_code == 404);
  CHECK(message.error_text == "NO_PEER");

  CHECK(!rdp::protocol::ParseLine("ERR 404", &message));
  CHECK(!rdp::protocol::ParseLine("ERR abc NO_PEER", &message));
  CHECK(!rdp::protocol::ParseLine("ERR 99 X", &message));
  CHECK(!rdp::protocol::ParseLine("ERR 600 X", &message));
}

void TestParseInvite() {
  rdp::protocol::Message message;

  CHECK(rdp::protocol::ParseLine("INVITE 0", &message));
  CHECK(message.type == rdp::protocol::MessageType::kInvite);
  CHECK(message.invite_length == 0);

  CHECK(rdp::protocol::ParseLine("INVITE 65536", &message));
  CHECK(message.invite_length == 65536);

  CHECK(rdp::protocol::ParseLine("INVITE 1048576", &message));
  CHECK(!rdp::protocol::ParseLine("INVITE -1", &message));
  CHECK(!rdp::protocol::ParseLine("INVITE abc", &message));
  CHECK(!rdp::protocol::ParseLine("INVITE 1048577", &message));
  CHECK(!rdp::protocol::ParseLine("INVITE 12 34", &message));
}

void TestLineLimit() {
  rdp::protocol::Message message;
  const std::string long_line = "REGISTER " + std::string(130, 'a');
  CHECK(!rdp::protocol::ParseLine(long_line, &message));
}

void TestMakers() {
  CHECK(rdp::protocol::MakeRegister("abc") == "REGISTER abc\n");
  CHECK(rdp::protocol::MakeConnect("abc") == "CONNECT abc\n");
  CHECK(rdp::protocol::MakeAttach("abc", 2) == "ATTACH abc 2\n");
  CHECK(rdp::protocol::MakeAttach("abc", 0).empty());
  CHECK(rdp::protocol::MakeAttach("bad key", 1).empty());
  CHECK(rdp::protocol::MakePair() == "PAIR\n");
  CHECK(rdp::protocol::MakeReady() == "READY\n");
  CHECK(rdp::protocol::MakeAck() == "ACK\n");
  CHECK(rdp::protocol::MakeError(404, "NO_PEER") == "ERR 404 NO_PEER\n");
  CHECK(rdp::protocol::MakeInviteHeader(1024) == "INVITE 1024\n");

  rdp::protocol::Message message;
  CHECK(rdp::protocol::ParseLine(rdp::protocol::MakeRegister("k-1"), &message));
  CHECK(message.type == rdp::protocol::MessageType::kRegister);
  CHECK(message.key == "k-1");

  CHECK(rdp::protocol::ParseLine(rdp::protocol::MakeError(400, "BAD_FORMAT"), &message));
  CHECK(message.error_code == 400);
  CHECK(message.error_text == "BAD_FORMAT");

  CHECK(rdp::protocol::ParseLine(rdp::protocol::MakeInviteHeader(65536), &message));
  CHECK(message.invite_length == 65536);
}

void TestDpiScaling() {
  CHECK(rdp::ui::ScaleForDpi(10, 96) == 10);
  CHECK(rdp::ui::ScaleForDpi(10, 120) == 13);
  CHECK(rdp::ui::ScaleForDpi(10, 144) == 15);
}

void TestPumpBufferConfig() {
  _wputenv_s(L"RDP_PUMP_BUFFER", L"");
  CHECK(rdp::config::PumpBufferSize() == rdp::config::kPumpBufferSize);

  _wputenv_s(L"RDP_PUMP_BUFFER", L"131072");
  CHECK(rdp::config::PumpBufferSize() == 131072);

  _wputenv_s(L"RDP_PUMP_BUFFER", L"abc");
  CHECK(rdp::config::PumpBufferSize() == rdp::config::kPumpBufferSize);

  _wputenv_s(L"RDP_PUMP_BUFFER", L"1024");
  CHECK(rdp::config::PumpBufferSize() == 4096);

  _wputenv_s(L"RDP_PUMP_BUFFER", L"2097152");
  CHECK(rdp::config::PumpBufferSize() == 1048576);

  _wputenv_s(L"RDP_PUMP_BUFFER", L"");
}

struct SocketPair {
  SOCKET a = INVALID_SOCKET;
  SOCKET b = INVALID_SOCKET;
};

SOCKET CreateLoopbackListener(uint16_t* port) {
  SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) {
    return INVALID_SOCKET;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      listen(listener, 1) != 0) {
    closesocket(listener);
    return INVALID_SOCKET;
  }
  int length = sizeof(address);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    closesocket(listener);
    return INVALID_SOCKET;
  }
  *port = ntohs(address.sin_port);
  return listener;
}

SocketPair CreateSocketPair() {
  SocketPair pair;
  uint16_t port = 0;
  SOCKET listener = CreateLoopbackListener(&port);
  if (listener == INVALID_SOCKET) {
    return pair;
  }

  pair.b = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(port);
  if (pair.b == INVALID_SOCKET ||
      connect(pair.b, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    rdp::net::CloseSocket(pair.b);
    closesocket(listener);
    return SocketPair{};
  }

  pair.a = accept(listener, nullptr, nullptr);
  closesocket(listener);
  if (pair.a == INVALID_SOCKET) {
    rdp::net::CloseSocket(pair.b);
    return SocketPair{};
  }
  rdp::net::SetNoDelay(pair.a);
  rdp::net::SetNoDelay(pair.b);
  return pair;
}

void ClosePair(SocketPair* pair) {
  rdp::net::CloseSocket(pair->a);
  rdp::net::CloseSocket(pair->b);
  pair->a = INVALID_SOCKET;
  pair->b = INVALID_SOCKET;
}

void TestLineReaderHalfPacket() {
  SocketPair pair = CreateSocketPair();
  CHECK(pair.a != INVALID_SOCKET);
  CHECK(pair.b != INVALID_SOCKET);
  if (pair.a == INVALID_SOCKET || pair.b == INVALID_SOCKET) {
    return;
  }

  std::thread writer([client = pair.b] {
    send(client, "PAI", 3, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    send(client, "R\r\n", 4, 0);
  });

  rdp::net::LineReader reader(pair.a, 128);
  std::string line;
  std::string error;
  CHECK(reader.ReadLine(&line, 1000, &error));
  CHECK(line == "PAIR");
  writer.join();
  ClosePair(&pair);
}

void TestLineReaderBufferedData() {
  SocketPair pair = CreateSocketPair();
  CHECK(pair.a != INVALID_SOCKET && pair.b != INVALID_SOCKET);
  if (pair.a == INVALID_SOCKET || pair.b == INVALID_SOCKET) {
    return;
  }

  const std::string payload = "PAIR\nextra";
  send(pair.b, payload.data(), static_cast<int>(payload.size()), 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));

  rdp::net::LineReader reader(pair.a, 128);
  std::string line;
  std::string error;
  CHECK(reader.ReadLine(&line, 1000, &error));
  CHECK(line == "PAIR");
  CHECK(reader.TakeBuffered() == "extra");
  ClosePair(&pair);
}

void TestLineReaderRejectsTooLong() {
  SocketPair pair = CreateSocketPair();
  CHECK(pair.a != INVALID_SOCKET && pair.b != INVALID_SOCKET);
  if (pair.a == INVALID_SOCKET || pair.b == INVALID_SOCKET) {
    return;
  }

  std::string long_line(200, 'a');
  long_line.push_back('\n');
  send(pair.b, long_line.data(), static_cast<int>(long_line.size()), 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));

  rdp::net::LineReader reader(pair.a, 128);
  std::string line;
  std::string error;
  CHECK(!reader.ReadLine(&line, 1000, &error));
  CHECK(error.find("too long") != std::string::npos);
  ClosePair(&pair);
}

void TestLineReaderReadExactBuffered() {
  SocketPair pair = CreateSocketPair();
  CHECK(pair.a != INVALID_SOCKET && pair.b != INVALID_SOCKET);
  if (pair.a == INVALID_SOCKET || pair.b == INVALID_SOCKET) {
    return;
  }

  // 头部与载荷粘连到达：ReadLine 的缓冲需先被 ReadExact 消费
  const std::string payload = "INVITE 5\nhelloEXTRA";
  send(pair.b, payload.data(), static_cast<int>(payload.size()), 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));

  rdp::net::LineReader reader(pair.a, 128);
  std::string line;
  std::string body;
  std::string error;
  CHECK(reader.ReadLine(&line, 1000, &error));
  CHECK(line == "INVITE 5");
  CHECK(reader.ReadExact(5, &body, 1000, &error));
  CHECK(body == "hello");
  CHECK(reader.TakeBuffered() == "EXTRA");
  ClosePair(&pair);
}

void TestLineReaderReadExactSplit() {
  SocketPair pair = CreateSocketPair();
  CHECK(pair.a != INVALID_SOCKET && pair.b != INVALID_SOCKET);
  if (pair.a == INVALID_SOCKET || pair.b == INVALID_SOCKET) {
    return;
  }

  std::thread writer([client = pair.b] {
    send(client, "INVITE 10\n", 10, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    send(client, "abcde", 5, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    send(client, "fghij", 5, 0);
  });

  rdp::net::LineReader reader(pair.a, 128);
  std::string line;
  std::string body;
  std::string error;
  CHECK(reader.ReadLine(&line, 1000, &error));
  CHECK(line == "INVITE 10");
  CHECK(reader.ReadExact(10, &body, 1000, &error));
  CHECK(body == "abcdefghij");
  writer.join();
  ClosePair(&pair);
}

void TestLoopbackListenerAccept() {
  uint16_t port = 0;
  std::string error;
  SOCKET listener = rdp::net::CreateLoopbackListener(&port, &error);
  CHECK(listener != INVALID_SOCKET);
  CHECK(port != 0);
  if (listener == INVALID_SOCKET) {
    return;
  }

  std::thread connector([port] {
    std::string connect_error;
    SOCKET client = rdp::net::ConnectWithTimeout("127.0.0.1", port, 1000, &connect_error);
    if (client != INVALID_SOCKET) {
      send(client, "x", 1, 0);
      rdp::net::CloseSocket(client);
    }
  });

  std::atomic<bool> stopping{false};
  SOCKET accepted = rdp::net::AcceptWithTimeout(listener, 2000, &stopping, &error);
  CHECK(accepted != INVALID_SOCKET);
  connector.join();
  if (accepted != INVALID_SOCKET) {
    char byte = 0;
    CHECK(rdp::net::RecvN(accepted, &byte, 1, 1000, &error));
    CHECK(byte == 'x');
  }
  rdp::net::CloseSocket(accepted);
  rdp::net::CloseSocket(listener);
}

void TestAcceptTimeout() {
  uint16_t port = 0;
  std::string error;
  SOCKET listener = rdp::net::CreateLoopbackListener(&port, &error);
  CHECK(listener != INVALID_SOCKET);
  if (listener == INVALID_SOCKET) {
    return;
  }

  std::atomic<bool> stopping{false};
  const auto start = std::chrono::steady_clock::now();
  SOCKET accepted = rdp::net::AcceptWithTimeout(listener, 300, &stopping, &error);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  CHECK(accepted == INVALID_SOCKET);
  CHECK(error.find("timeout") != std::string::npos);
  CHECK(elapsed >= std::chrono::milliseconds(250));
  rdp::net::CloseSocket(listener);
}

void TestSendRecvAll() {
  SocketPair pair = CreateSocketPair();
  CHECK(pair.a != INVALID_SOCKET && pair.b != INVALID_SOCKET);
  if (pair.a == INVALID_SOCKET || pair.b == INVALID_SOCKET) {
    return;
  }

  const std::string payload(1 << 20, 'x');
  bool send_ok = false;
  std::thread writer([client = pair.b, &payload, &send_ok] {
    std::string error;
    send_ok = rdp::net::SendAll(client, payload.data(), payload.size(), 5000, &error);
  });

  std::string received(payload.size(), '\0');
  std::string error;
  CHECK(rdp::net::RecvN(pair.a, received.data(), received.size(), 5000, &error));
  writer.join();
  CHECK(send_ok);
  CHECK(received == payload);
  ClosePair(&pair);
}

void TestConnectFailure() {
  uint16_t port = 0;
  SOCKET listener = CreateLoopbackListener(&port);
  CHECK(listener != INVALID_SOCKET);
  if (listener == INVALID_SOCKET) {
    return;
  }
  closesocket(listener);

  std::string error;
  SOCKET socket = rdp::net::ConnectWithTimeout("127.0.0.1", port, 500, &error);
  CHECK(socket == INVALID_SOCKET);
  CHECK(!error.empty());

  error.clear();
  socket = rdp::net::ConnectWithTimeout("192.0.2.1", 9, 300, &error);
  CHECK(socket == INVALID_SOCKET);
  CHECK(!error.empty());
}

void TestPumpRelaysData() {
  SocketPair left = CreateSocketPair();
  SocketPair right = CreateSocketPair();
  CHECK(left.a != INVALID_SOCKET && left.b != INVALID_SOCKET);
  CHECK(right.a != INVALID_SOCKET && right.b != INVALID_SOCKET);
  if (left.a == INVALID_SOCKET || left.b == INVALID_SOCKET || right.a == INVALID_SOCKET ||
      right.b == INVALID_SOCKET) {
    ClosePair(&left);
    ClosePair(&right);
    return;
  }

  rdp::net::Pump pump(left.b, right.a);
  left.b = INVALID_SOCKET;
  right.a = INVALID_SOCKET;
  pump.Start();

  std::string error;
  CHECK(rdp::net::SendAll(left.a, "hello", 5, 2000, &error));
  char buffer[5]{};
  CHECK(rdp::net::RecvN(right.b, buffer, 5, 2000, &error));
  CHECK(std::memcmp(buffer, "hello", 5) == 0);

  CHECK(rdp::net::SendAll(right.b, "world", 5, 2000, &error));
  char reverse[5]{};
  CHECK(rdp::net::RecvN(left.a, reverse, 5, 2000, &error));
  CHECK(std::memcmp(reverse, "world", 5) == 0);

  pump.Stop();
  pump.Join();
  CHECK(pump.ok());
  ClosePair(&left);
  ClosePair(&right);
}

void TestPumpInitialBuffer() {
  SocketPair left = CreateSocketPair();
  SocketPair right = CreateSocketPair();
  CHECK(left.a != INVALID_SOCKET && right.b != INVALID_SOCKET);
  if (left.a == INVALID_SOCKET || left.b == INVALID_SOCKET || right.a == INVALID_SOCKET ||
      right.b == INVALID_SOCKET) {
    ClosePair(&left);
    ClosePair(&right);
    return;
  }

  rdp::net::Pump pump(left.b, right.a, "early", "");
  left.b = INVALID_SOCKET;
  right.a = INVALID_SOCKET;
  pump.Start();

  char buffer[5]{};
  std::string error;
  CHECK(rdp::net::RecvN(right.b, buffer, 5, 2000, &error));
  CHECK(std::memcmp(buffer, "early", 5) == 0);

  pump.Stop();
  pump.Join();
  CHECK(pump.ok());
  ClosePair(&left);
  ClosePair(&right);
}

void TestPumpIdleTracking() {
  SocketPair in = CreateSocketPair();
  SocketPair out = CreateSocketPair();
  CHECK(in.a != INVALID_SOCKET && in.b != INVALID_SOCKET);
  CHECK(out.a != INVALID_SOCKET && out.b != INVALID_SOCKET);
  if (in.a == INVALID_SOCKET || in.b == INVALID_SOCKET || out.a == INVALID_SOCKET ||
      out.b == INVALID_SOCKET) {
    ClosePair(&in);
    ClosePair(&out);
    return;
  }

  rdp::net::Pump pump(in.a, out.a);
  in.a = INVALID_SOCKET;
  out.a = INVALID_SOCKET;
  pump.Start();

  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  const long long idle_before = pump.idle_ms();
  CHECK(idle_before >= 120);

  std::string error;
  CHECK(rdp::net::SendAll(in.b, "z", 1, 1000, &error));
  char byte = 0;
  CHECK(rdp::net::RecvN(out.b, &byte, 1, 1000, &error));
  CHECK(byte == 'z');
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const long long idle_after = pump.idle_ms();
  CHECK(idle_after < 150);
  CHECK(idle_after < idle_before);

  pump.Stop();
  pump.Join();
  CHECK(pump.ok());
  ClosePair(&in);
  ClosePair(&out);
}

struct FakeRelay {
  SOCKET listener = INVALID_SOCKET;
  uint16_t port = 0;
  std::string response;
  std::string received;
  int hold_ms = 100;
  std::thread thread;
};

bool StartFakeRelay(FakeRelay* relay, const std::string& response, int hold_ms = 100) {
  relay->response = response;
  relay->hold_ms = hold_ms;
  relay->listener = CreateLoopbackListener(&relay->port);
  if (relay->listener == INVALID_SOCKET) {
    return false;
  }
  relay->thread = std::thread([relay] {
    SOCKET client = accept(relay->listener, nullptr, nullptr);
    if (client == INVALID_SOCKET) {
      return;
    }
    char ch = 0;
    while (recv(client, &ch, 1, 0) == 1) {
      relay->received.push_back(ch);
      if (ch == '\n') {
        break;
      }
    }
    int sent = 0;
    while (sent < static_cast<int>(relay->response.size())) {
      const int written =
          send(client, relay->response.data() + sent,
               static_cast<int>(relay->response.size()) - sent, 0);
      if (written <= 0) {
        break;
      }
      sent += written;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(relay->hold_ms));
    closesocket(client);
  });
  return true;
}

void StopFakeRelay(FakeRelay* relay) {
  if (relay->listener != INVALID_SOCKET) {
    closesocket(relay->listener);
    relay->listener = INVALID_SOCKET;
  }
  if (relay->thread.joinable()) {
    relay->thread.join();
  }
}

void TestRelaySessionRegister() {
  FakeRelay relay;
  CHECK(StartFakeRelay(&relay, "READY\n"));
  if (relay.listener == INVALID_SOCKET) {
    return;
  }

  rdp::net::RelaySession session;
  std::string error;
  CHECK(session.Connect("127.0.0.1", relay.port, 1000, &error));
  CHECK(session.RegisterServer("key-1", 1000, &error));
  session.Close();
  StopFakeRelay(&relay);
  CHECK(relay.received == "REGISTER key-1\n");
}

void TestRelaySessionAttach() {
  FakeRelay relay;
  CHECK(StartFakeRelay(&relay, "PAIR\n"));
  if (relay.listener == INVALID_SOCKET) {
    return;
  }

  rdp::net::RelaySession session;
  std::string error;
  CHECK(session.Connect("127.0.0.1", relay.port, 1000, &error));
  CHECK(session.Attach("key-9", 3, 1000, &error));
  session.Close();
  StopFakeRelay(&relay);
  CHECK(relay.received == "ATTACH key-9 3\n");
}

void TestRelaySessionReadLineIfAnyTimeout() {
  FakeRelay relay;
  CHECK(StartFakeRelay(&relay, "READY\n", 1500));
  if (relay.listener == INVALID_SOCKET) {
    return;
  }

  rdp::net::RelaySession session;
  std::string error;
  CHECK(session.Connect("127.0.0.1", relay.port, 1000, &error));
  CHECK(session.RegisterServer("key-t", 1000, &error));

  std::string line;
  bool timed_out = false;
  const auto start = std::chrono::steady_clock::now();
  CHECK(!session.ReadLineIfAny(&line, 300, &timed_out, &error));
  const auto elapsed = std::chrono::steady_clock::now() - start;
  CHECK(timed_out);
  CHECK(error.empty());
  CHECK(elapsed >= std::chrono::milliseconds(250));
  session.Close();
  StopFakeRelay(&relay);
}

void TestRelaySessionViewer() {
  FakeRelay relay;
  CHECK(StartFakeRelay(&relay, "PAIR\n"));
  if (relay.listener == INVALID_SOCKET) {
    return;
  }

  rdp::net::RelaySession session;
  std::string error;
  CHECK(session.Connect("127.0.0.1", relay.port, 1000, &error));
  CHECK(session.ConnectAsViewer("key-2", 1000, &error));
  session.Close();
  StopFakeRelay(&relay);
  CHECK(relay.received == "CONNECT key-2\n");
}

void TestRelaySessionError() {
  FakeRelay relay;
  CHECK(StartFakeRelay(&relay, "ERR 404 NO_PEER\n"));
  if (relay.listener == INVALID_SOCKET) {
    return;
  }

  rdp::net::RelaySession session;
  std::string error;
  CHECK(session.Connect("127.0.0.1", relay.port, 1000, &error));
  CHECK(!session.RegisterServer("missing", 1000, &error));
  CHECK(error.find("404") != std::string::npos);
  CHECK(session.last_error_code() == 404);
  session.Close();
  StopFakeRelay(&relay);
}

void TestRelaySessionBuffered() {
  FakeRelay relay;
  CHECK(StartFakeRelay(&relay, "READY\nextra"));
  if (relay.listener == INVALID_SOCKET) {
    return;
  }

  rdp::net::RelaySession session;
  std::string error;
  CHECK(session.Connect("127.0.0.1", relay.port, 1000, &error));
  CHECK(session.RegisterServer("key-3", 1000, &error));
  CHECK(session.TakeBuffered() == "extra");
  session.Close();
  StopFakeRelay(&relay);
}

void TestRelaySessionAgainstRealRelay() {
  char endpoint_buffer[256]{};
  const DWORD endpoint_length =
      GetEnvironmentVariableA("RDP_TEST_RELAY", endpoint_buffer, sizeof(endpoint_buffer));
  if (endpoint_length == 0 || endpoint_length >= sizeof(endpoint_buffer)) {
    return;
  }

  const std::string text(endpoint_buffer, endpoint_length);
  const std::size_t colon = text.rfind(':');
  CHECK(colon != std::string::npos);
  if (colon == std::string::npos) {
    return;
  }
  const std::string host = text.substr(0, colon);
  const int port_number = std::atoi(text.c_str() + colon + 1);
  CHECK(port_number > 0 && port_number <= 65535);
  if (port_number <= 0 || port_number > 65535) {
    return;
  }

  const std::string key = "integration-key";
  rdp::net::RelaySession server;
  rdp::net::RelaySession client;
  std::string server_error;
  std::string client_error;
  bool client_ok = false;

  CHECK(server.Connect(host, static_cast<uint16_t>(port_number), 2000, &server_error));
  CHECK(server.RegisterServer(key, 2000, &server_error));

  std::string viewer_line;
  CHECK(server.ReadLine(&viewer_line, 3000, &server_error));
  CHECK(viewer_line.rfind("VIEWER ", 0) == 0);
  const uint32_t viewer_id =
      static_cast<uint32_t>(std::atoi(viewer_line.c_str() + std::strlen("VIEWER ")));
  CHECK(viewer_id > 0);
  if (viewer_id == 0) {
    server.Close();
    return;
  }

  std::thread client_thread([&] {
    if (!client.Connect(host, static_cast<uint16_t>(port_number), 2000, &client_error)) {
      return;
    }
    if (!client.ConnectAsViewer(key, 3000, &client_error)) {
      return;
    }
    char buffer[4]{};
    std::string error;
    if (!rdp::net::RecvN(client.socket(), buffer, 4, 2000, &error)) {
      return;
    }
    if (!rdp::net::SendAll(client.socket(), "pong", 4, 2000, &error)) {
      return;
    }
    client_ok = std::memcmp(buffer, "ping", 4) == 0;
  });

  CHECK(server.Attach(key, viewer_id, 3000, &server_error));
  std::string error;
  CHECK(rdp::net::SendAll(server.socket(), "ping", 4, 2000, &error));
  char reply[4]{};
  CHECK(rdp::net::RecvN(server.socket(), reply, 4, 2000, &error));
  CHECK(std::memcmp(reply, "pong", 4) == 0);

  client_thread.join();
  CHECK(client_ok);
  server.Close();
  client.Close();
}

std::size_t CountOccurrences(const std::string& text, const std::string& needle) {
  std::size_t count = 0;
  std::size_t position = 0;
  while ((position = text.find(needle, position)) != std::string::npos) {
    ++count;
    position += needle.size();
  }
  return count;
}

const char kSampleInvitation[] =
    "<E><A KH=\"h1\" KH2=\"sha256:h2\" ID=\"id\"/><C><T ID=\"1\" SID=\"42\">"
    "<L P=\"49749\" N=\"192.168.1.10\"/><L P=\"49751\" U=\"wss://x\"/>"
    "</T></C></E>";

void TestInvitationParse() {
  rdp::invitation::Listener listener;
  CHECK(rdp::invitation::ParseFirstListener(kSampleInvitation, &listener));
  CHECK(listener.address == "192.168.1.10");
  CHECK(listener.port == 49749);

  CHECK(!rdp::invitation::ParseFirstListener("", &listener));
  CHECK(!rdp::invitation::ParseFirstListener("<E></E>", &listener));
  CHECK(!rdp::invitation::ParseFirstListener("<E><L P=\"1\"/></E>", &listener));
  CHECK(!rdp::invitation::ParseFirstListener("<E><L N=\"host\"/></E>", &listener));

  CHECK(rdp::invitation::ParsePreferredListener(kSampleInvitation, &listener));
  CHECK(listener.address == "192.168.1.10");
  CHECK(listener.port == 49749);

  const char ipv6_first[] =
      "<E><C><T ID=\"1\"><L P=\"1\" N=\"fe80::1%24\"/><L P=\"2\" N=\"10.0.0.5\"/>"
      "</T></C></E>";
  CHECK(rdp::invitation::ParsePreferredListener(ipv6_first, &listener));
  CHECK(listener.address == "10.0.0.5");
  CHECK(listener.port == 2);
}

void TestInvitationRewrite() {
  std::string rewritten;
  CHECK(rdp::invitation::RewriteForLoopback(kSampleInvitation, "127.0.0.1", 55000, &rewritten));

  CHECK(rewritten.find("N=\"127.0.0.1\"") != std::string::npos);
  CHECK(rewritten.find("P=\"55000\"") != std::string::npos);
  CHECK(rewritten.find("192.168.1.10") == std::string::npos);
  CHECK(rewritten.find("49749") == std::string::npos);
  CHECK(rewritten.find("49751") == std::string::npos);
  CHECK(rewritten.find("U=") == std::string::npos);
  CHECK(CountOccurrences(rewritten, "<L") == 1);

  CHECK(rewritten.find("KH=\"h1\"") != std::string::npos);
  CHECK(rewritten.find("KH2=\"sha256:h2\"") != std::string::npos);
  CHECK(rewritten.find("ID=\"id\"") != std::string::npos);
  CHECK(rewritten.find("SID=\"42\"") != std::string::npos);

  // 缺少可用监听端点时必须报错
  std::string unchanged;
  CHECK(!rdp::invitation::RewriteForLoopback("<E></E>", "127.0.0.1", 55000, &unchanged));
  CHECK(!rdp::invitation::RewriteForLoopback(
      "<E><C><T ID=\"1\"><L P=\"1\"/></T></C></E>", "127.0.0.1", 55000, &unchanged));
  CHECK(!rdp::invitation::RewriteForLoopback("<L N=\"host\" P=\"0\"/>", "127.0.0.1", 55000,
                                             &unchanged));
}

void TestJsonBasic() {
  rdp::json::Value root;
  std::string error;
  CHECK(rdp::json::Parse(
      "{\"v\":1,\"id\":7,\"cmd\":\"ping\",\"ok\":true,\"nil\":null,"
      "\"args\":{\"pad\":\"x\"}}",
      &root, &error));
  CHECK(root.is_object());
  CHECK(root.GetNumber("v") == 1.0);
  CHECK(root.GetNumber("id") == 7.0);
  CHECK(root.GetString("cmd") == "ping");
  CHECK(root.GetBool("ok"));
  const rdp::json::Value* nil = root.Find("nil");
  CHECK(nil != nullptr && nil->is_null());
  const rdp::json::Value* args = root.Find("args");
  CHECK(args != nullptr && args->GetString("pad") == "x");

  const std::string text = rdp::json::Serialize(root);
  rdp::json::Value again;
  CHECK(rdp::json::Parse(text, &again));
  CHECK(again.GetString("cmd") == "ping");
  CHECK(again.GetNumber("id") == 7.0);
}

void TestJsonEscapes() {
  rdp::json::Value root;
  CHECK(rdp::json::Parse(
      "{\"s\":\"a\\\"b\\\\c\\/d\\n\\t\\u4e2d\\u6587\"}", &root));
  CHECK(root.GetString("s") == std::string("a\"b\\c/d\n\t中文"));

  const std::string text = rdp::json::Serialize(root);
  rdp::json::Value again;
  CHECK(rdp::json::Parse(text, &again));
  CHECK(again.GetString("s") == root.GetString("s"));
}

void TestJsonInvalid() {
  rdp::json::Value value;
  CHECK(!rdp::json::Parse("", &value));
  CHECK(!rdp::json::Parse("[1,2]", &value));
  CHECK(!rdp::json::Parse("{\"a\":[1]}", &value));
  CHECK(!rdp::json::Parse("{\"a\":1} trailing", &value));
  CHECK(!rdp::json::Parse("{\"a\":}", &value));
  CHECK(!rdp::json::Parse("{\"a\":\"unterminated}", &value));
  CHECK(!rdp::json::Parse("{\"a\":\"bad\ncontrol\"}", &value));
  CHECK(!rdp::json::Parse(
      "{\"a\":{\"b\":{\"c\":{\"d\":{\"e\":{\"f\":{\"g\":{\"h\":{\"i\":1}}}}}}}}}", &value));
}

void TestJsonNumbers() {
  rdp::json::Value root;
  CHECK(rdp::json::Parse("{\"a\":0,\"b\":4294967295,\"c\":-3,\"d\":1.5,\"e\":1e3}", &root));
  CHECK(root.GetNumber("a") == 0.0);
  CHECK(root.GetNumber("b") == 4294967295.0);
  CHECK(root.GetNumber("c") == -3.0);
  CHECK(root.GetNumber("d") == 1.5);
  CHECK(root.GetNumber("e") == 1000.0);
  CHECK(rdp::json::Serialize(root).find("\"b\":4294967295") != std::string::npos);
}

void TestBase64() {
  CHECK(rdp::channel::Base64Encode("") == "");
  CHECK(rdp::channel::Base64Encode("a") == "YQ==");
  CHECK(rdp::channel::Base64Encode("ab") == "YWI=");
  CHECK(rdp::channel::Base64Encode("abc") == "YWJj");

  std::string all;
  for (int value = 0; value < 256; ++value) {
    all.push_back(static_cast<char>(value));
  }
  std::string decoded;
  CHECK(rdp::channel::Base64Decode(rdp::channel::Base64Encode(all), &decoded));
  CHECK(decoded == all);
  CHECK(!rdp::channel::Base64Decode("A", &decoded));
  CHECK(!rdp::channel::Base64Decode("!!!!", &decoded));
}

void TestFrames() {
  std::vector<std::string> frames;
  std::string error;
  CHECK(rdp::channel::EncodeFrames(5, "hello", &frames, &error));
  CHECK(frames.size() == 1);
  CHECK(frames[0].rfind("RD2|5|0|1|", 0) == 0);
  CHECK(frames[0].size() <= rdp::channel::kMaxFrameSize);

  rdp::channel::FrameAssembler assembler;
  std::uint32_t msg_id = 0;
  std::string payload;
  CHECK(assembler.AddFrame(frames[0], &msg_id, &payload));
  CHECK(msg_id == 5);
  CHECK(payload == "hello");

  const std::string big(8192, 'x');
  CHECK(rdp::channel::EncodeFrames(9, big, &frames, &error));
  CHECK(frames.size() > 1);
  CHECK(frames.size() <= static_cast<std::size_t>(rdp::channel::kMaxFrames));
  assembler.Reset();
  bool complete = false;
  for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
    complete = assembler.AddFrame(*it, &msg_id, &payload);
  }
  CHECK(complete);
  CHECK(msg_id == 9);
  CHECK(payload == big);

  assembler.Reset();
  CHECK(!assembler.AddFrame(frames.front(), &msg_id, &payload));
  CHECK(!assembler.AddFrame(frames.front(), &msg_id, &payload));
  CHECK(assembler.AddFrame(frames[1], &msg_id, &payload) == false);
  CHECK(assembler.AddFrame("RD2|1|0|1|!!!!", &msg_id, &payload) == false);
}

void TestFrameEmpty() {
  std::vector<std::string> frames;
  CHECK(rdp::channel::EncodeFrames(1, "", &frames));
  CHECK(frames.size() == 1);
  rdp::channel::FrameAssembler assembler;
  std::uint32_t msg_id = 0;
  std::string payload = "sentinel";
  CHECK(assembler.AddFrame(frames[0], &msg_id, &payload));
  CHECK(msg_id == 1);
  CHECK(payload.empty());
}

void TestSha256() {
  CHECK(rdp::crypto::Sha256Hex(std::string("abc")) ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(rdp::crypto::Sha256Hex(std::string("")).size() == 64);
  CHECK(rdp::crypto::Sha256Hex(std::string("abc", 2)) !=
        rdp::crypto::Sha256Hex(std::string("abc")));
}

void TestDpapi() {
  std::string blob;
  std::wstring error;
  CHECK(rdp::crypto::DpapiProtect("secret-key", &blob, &error));
  CHECK(!blob.empty());
  CHECK(blob != "secret-key");
  std::string plain;
  CHECK(rdp::crypto::DpapiUnprotect(blob, &plain, &error));
  CHECK(plain == "secret-key");
  CHECK(!rdp::crypto::DpapiUnprotect("not-a-blob", &plain, &error));
}

void TestConfigRoundTrip() {
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring root = std::wstring(temp) + L"rdp_r2_test_" +
                            std::to_wstring(GetCurrentProcessId());
  CreateDirectoryW(root.c_str(), nullptr);

  wchar_t old_appdata[MAX_PATH]{};
  const DWORD old_length = GetEnvironmentVariableW(L"APPDATA", old_appdata, MAX_PATH);

  SetEnvironmentVariableW(L"APPDATA", root.c_str());
  std::wstring error;

  rdp::config::ServerConfig server;
  server.relay_address = L"192.168.126.1:9000";
  server.key = L"secret-key";
  server.allow_control = true;
  server.autostart = true;
  CHECK(rdp::config::SaveServerConfig(server, &error));
  CHECK(error.empty());

  const std::wstring server_path = rdp::config::ServerConfigPath();
  std::ifstream file(server_path.c_str(), std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(file)),
                          std::istreambuf_iterator<char>());
  CHECK(bytes.find("secret-key") == std::string::npos);
  CHECK(bytes.find("key_enc") != std::string::npos);

  rdp::config::ServerConfig loaded;
  CHECK(rdp::config::LoadServerConfig(&loaded, &error));
  CHECK(loaded.relay_address == server.relay_address);
  CHECK(loaded.key == server.key);
  CHECK(loaded.allow_control);
  CHECK(loaded.autostart);

  WritePrivateProfileStringW(L"security", L"key_enc", L"!!!!", server_path.c_str());
  rdp::config::ServerConfig broken;
  error.clear();
  CHECK(rdp::config::LoadServerConfig(&broken, &error));
  CHECK(!error.empty());
  CHECK(broken.key.empty());

  rdp::config::ClientConfig client;
  client.relay_address = L"127.0.0.1:9000";
  client.key = L"client-key";
  error.clear();
  CHECK(rdp::config::SaveClientConfig(client, &error));
  rdp::config::ClientConfig client_loaded;
  CHECK(rdp::config::LoadClientConfig(&client_loaded, &error));
  CHECK(client_loaded.relay_address == client.relay_address);
  CHECK(client_loaded.key == client.key);

  DeleteFileW(rdp::config::ServerConfigPath().c_str());
  DeleteFileW(rdp::config::ClientConfigPath().c_str());
  RemoveDirectoryW((root + L"\\RemoteDesktop").c_str());
  RemoveDirectoryW(root.c_str());
  SetEnvironmentVariableW(L"APPDATA", old_length > 0 ? old_appdata : nullptr);
}

void TestAutostartCommand() {
  CHECK(rdp::autostart::BuildRunCommand(L"C:\\Program Files\\a b\\server.exe") ==
        L"\"C:\\Program Files\\a b\\server.exe\" --autostart");
  CHECK(rdp::autostart::BuildRunCommand(L"").empty());
}

void TestToolPaths() {
  std::wstring canonical;
  std::wstring error;

  CHECK(rdp::server::ResolveToolPath(L"sub\\tool.exe", &canonical, &error));
  CHECK(rdp::server::IsPathInsideTools(canonical));

  const std::wstring tools = rdp::server::ToolsDirectory();
  CHECK(!tools.empty());
  CHECK(rdp::server::ResolveToolPath(tools + L"\\abs.exe", &canonical, &error));
  CHECK(rdp::server::IsPathInsideTools(canonical));

  CHECK(!rdp::server::ResolveToolPath(L"..\\evil.exe", &canonical, &error));
  CHECK(!rdp::server::ResolveToolPath(L"C:\\Windows\\notepad.exe", &canonical, &error));
  CHECK(!rdp::server::ResolveToolPath(L"\\\\server\\share\\a.exe", &canonical, &error));
  CHECK(!rdp::server::ResolveToolPath(L"a:b.exe", &canonical, &error));
  CHECK(!rdp::server::ResolveToolPath(L"", &canonical, &error));

  CHECK(rdp::server::SanitizeFileName(L"../../evil?.exe") == L"evil");
  CHECK(rdp::server::SanitizeFileName(L"CON") == L"_CON");
  CHECK(rdp::server::SanitizeFileName(L"") == L"download.bin");
  CHECK(rdp::server::SanitizeFileName(L"a b c.exe") == L"a_b_c.exe");
}

std::string ReadFileBytes(const std::wstring& path) {
  std::ifstream file(path.c_str(), std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
}

bool WriteFileBytes(const std::wstring& path, const std::string& data) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD written = 0;
  const bool ok = WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written,
                            nullptr) != FALSE &&
                  written == data.size();
  CloseHandle(file);
  return ok;
}

bool FileExists(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// 极简 HTTP 服务：ok / 404 / redirect / big / slow
struct TestHttpServer {
  SOCKET listener = INVALID_SOCKET;
  std::uint16_t port = 0;
  std::string mode;
  std::atomic<bool> stop{false};
  std::thread thread;

  ~TestHttpServer() { Stop(); }

  bool Start(const std::string& requested_mode) {
    mode = requested_mode;
    std::string error;
    listener = rdp::net::CreateLoopbackListener(&port, &error);
    if (listener == INVALID_SOCKET) {
      return false;
    }
    thread = std::thread([this] { Run(); });
    return true;
  }

  void Stop() {
    stop.store(true);
    rdp::net::CloseSocket(listener);
    listener = INVALID_SOCKET;
    if (thread.joinable()) {
      thread.join();
    }
  }

  void Run() {
    while (!stop.load()) {
      std::string error;
      SOCKET client = rdp::net::AcceptWithTimeout(listener, 100, &stop, &error);
      if (client == INVALID_SOCKET) {
        continue;
      }
      rdp::net::SetSocketTimeouts(client, 2000);
      std::string request;
      char buffer[1024]{};
      while (request.find("\r\n\r\n") == std::string::npos) {
        const int received = recv(client, buffer, sizeof(buffer), 0);
        if (received <= 0) {
          break;
        }
        request.append(buffer, static_cast<std::size_t>(received));
        if (request.size() > 8192) {
          break;
        }
      }

      std::string response;
      if (mode == "redirect" && request.find("GET /redirect") != std::string::npos) {
        response = "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:" +
                   std::to_string(port) +
                   "/ok\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      } else if (mode == "404") {
        response = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      } else if (mode == "big") {
        response =
            "HTTP/1.1 200 OK\r\nContent-Length: 104857601\r\nConnection: close\r\n\r\n";
      } else if (mode == "slow") {
        response = "HTTP/1.1 200 OK\r\nContent-Length: 20480\r\nConnection: close\r\n\r\n" +
                   std::string(1024, 's');
      } else {
        response = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhello";
      }
      rdp::net::SendAll(client, response.data(), response.size(), 2000, &error);
      if (mode == "slow") {
        for (int index = 0; index < 19 && !stop.load(); ++index) {
          std::this_thread::sleep_for(std::chrono::milliseconds(50));
          const std::string chunk(1024, 's');
          if (!rdp::net::SendAll(client, chunk.data(), chunk.size(), 2000, &error)) {
            break;
          }
        }
      }
      rdp::net::CloseSocket(client);
    }
  }
};

std::string HttpUrl(const TestHttpServer& server, const std::string& path) {
  return "http://127.0.0.1:" + std::to_string(server.port) + path;
}

void TestDownloadHttp() {
  const std::string expected = rdp::crypto::Sha256Hex(std::string("hello"));
  const std::wstring tools = rdp::server::ToolsDirectory();
  const std::wstring file_ok = tools + L"\\unit_ok.bin";
  const std::wstring file_redirect = tools + L"\\unit_redirect.bin";
  const std::wstring file_404 = tools + L"\\unit_404.bin";
  const std::wstring file_big = tools + L"\\unit_big.bin";
  const std::wstring file_hash = tools + L"\\unit_hash.bin";
  const std::wstring file_slow = tools + L"\\unit_slow.bin";

  TestHttpServer ok;
  CHECK(ok.Start("ok"));
  if (ok.port != 0) {
    const rdp::server::DownloadResult result =
        rdp::server::DownloadToTools(HttpUrl(ok, "/ok"), expected, L"unit_ok.bin");
    CHECK(result.ok);
    CHECK(result.code == "OK");
    CHECK(result.size == 5);
    CHECK(ReadFileBytes(file_ok) == "hello");
  }
  ok.Stop();

  TestHttpServer not_found;
  CHECK(not_found.Start("404"));
  if (not_found.port != 0) {
    const rdp::server::DownloadResult result =
        rdp::server::DownloadToTools(HttpUrl(not_found, "/missing"), expected, L"unit_404.bin");
    CHECK(!result.ok);
    CHECK(result.code == "E_HTTP");
    CHECK(!FileExists(file_404));
  }
  not_found.Stop();

  TestHttpServer redirect;
  CHECK(redirect.Start("redirect"));
  if (redirect.port != 0) {
    const rdp::server::DownloadResult result =
        rdp::server::DownloadToTools(HttpUrl(redirect, "/redirect"), expected,
                                     L"unit_redirect.bin");
    CHECK(result.ok);
    CHECK(ReadFileBytes(file_redirect) == "hello");
  }
  redirect.Stop();

  TestHttpServer big;
  CHECK(big.Start("big"));
  if (big.port != 0) {
    const rdp::server::DownloadResult result =
        rdp::server::DownloadToTools(HttpUrl(big, "/big"), expected, L"unit_big.bin");
    CHECK(!result.ok);
    CHECK(result.code == "E_TOOBIG");
    CHECK(!FileExists(file_big));
  }
  big.Stop();

  TestHttpServer wrong_hash;
  CHECK(wrong_hash.Start("ok"));
  if (wrong_hash.port != 0) {
    const rdp::server::DownloadResult result = rdp::server::DownloadToTools(
        HttpUrl(wrong_hash, "/ok"), std::string(64, '0'), L"unit_hash.bin");
    CHECK(!result.ok);
    CHECK(result.code == "E_HASH");
    CHECK(!FileExists(file_hash));
  }
  wrong_hash.Stop();

  TestHttpServer slow;
  CHECK(slow.Start("slow"));
  if (slow.port != 0) {
    std::atomic<bool> cancel{false};
    rdp::server::DownloadResult result;
    std::thread downloader([&] {
      result = rdp::server::DownloadToTools(HttpUrl(slow, "/slow"), std::string(64, '0'),
                                            L"unit_slow.bin", &cancel);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    cancel.store(true);
    downloader.join();
    CHECK(!result.ok);
    CHECK(result.code == "E_CANCELLED");
    CHECK(!FileExists(file_slow));
    CHECK(!FileExists(file_slow + L".part"));
  }
  slow.Stop();

  DeleteFileW(file_ok.c_str());
  DeleteFileW(file_redirect.c_str());
  DeleteFileW(file_404.c_str());
  DeleteFileW(file_big.c_str());
  DeleteFileW(file_hash.c_str());
  DeleteFileW(file_slow.c_str());
  DeleteFileW((tools + L"\\.verified.ini").c_str());
}

void TestExecValidation() {
  const std::wstring tools = rdp::server::ToolsDirectory();
  const std::wstring file = tools + L"\\unit_exec.bin";
  WriteFileBytes(file, "abc");

  std::wstring canonical;
  std::wstring error;
  CHECK(rdp::server::ResolveToolPath(L"unit_exec.bin", &canonical, &error));
  CHECK(rdp::server::RecordVerifiedFile(canonical, rdp::crypto::Sha256Hex(std::string("abc")),
                                        &error));
  WriteFileBytes(file, "xyz");

  std::uint32_t pid = 0;
  std::string code;
  std::wstring message;
  CHECK(!rdp::server::ExecTool(L"unit_exec.bin", &pid, &code, &message));
  CHECK(code == "E_NOTVERIFIED");

  CHECK(!rdp::server::ExecTool(L"C:\\Windows\\notepad.exe", &pid, &code, &message));
  CHECK(code == "E_PATH");

  DeleteFileW(file.c_str());
  DeleteFileW((tools + L"\\.verified.ini").c_str());
}

void TestAuditLog() {
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring root = std::wstring(temp) + L"rdp_audit_test_" +
                            std::to_wstring(GetCurrentProcessId());
  CreateDirectoryW(root.c_str(), nullptr);
  wchar_t old_appdata[MAX_PATH]{};
  const DWORD old_length = GetEnvironmentVariableW(L"APPDATA", old_appdata, MAX_PATH);
  SetEnvironmentVariableW(L"APPDATA", root.c_str());

  rdp::server::AppendAudit("download", "OK", L"unit.bin", 123, 0);
  const std::wstring log_path = root + L"\\RemoteDesktop\\audit.log";
  const std::string text = ReadFileBytes(log_path);
  CHECK(text.find("download") != std::string::npos);
  CHECK(text.find("OK") != std::string::npos);
  CHECK(text.find("unit.bin") != std::string::npos);
  CHECK(text.find("secret") == std::string::npos);

  DeleteFileW(log_path.c_str());
  RemoveDirectoryW((root + L"\\RemoteDesktop").c_str());
  RemoveDirectoryW(root.c_str());
  SetEnvironmentVariableW(L"APPDATA", old_length > 0 ? old_appdata : nullptr);
}

std::string LastReplyCode(const std::vector<std::string>& replies) {
  if (replies.empty()) {
    return {};
  }
  rdp::json::Value value;
  if (!rdp::json::Parse(replies.back(), &value)) {
    return "BAD_JSON";
  }
  return value.GetString("code");
}

void TestCommandServer() {
  HWND notify = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                nullptr, nullptr);
  CHECK(notify != nullptr);

  long controller = 1;
  std::vector<std::string> replies;
  {
    rdp::server::CommandServer server(
        notify,
        [&](long, std::uint32_t, const std::string& json) { replies.push_back(json); },
        [&]() { return controller; },
        []() {
          rdp::json::Value data = rdp::json::Value::Object();
          data.Set("viewers", rdp::json::Value(1.0));
          data.Set("allow_control", rdp::json::Value(true));
          return data;
        },
        []() { return false; },
        []() { return false; });

    auto send = [&](long attendee, std::uint32_t id, const std::string& cmd,
                    const rdp::json::Value& args) {
      rdp::json::Value root = rdp::json::Value::Object();
      root.Set("v", rdp::json::Value(1.0));
      root.Set("id", rdp::json::Value(static_cast<double>(id)));
      root.Set("cmd", rdp::json::Value(cmd));
      root.Set("args", args);
      std::vector<std::string> frames;
      CHECK(rdp::channel::EncodeFrames(id, rdp::json::Serialize(root), &frames));
      server.HandleFrame(attendee, frames.front());
    };

    send(1, 1, "ping", rdp::json::Value::Object());
    CHECK(LastReplyCode(replies) == "OK");
    send(1, 2, "status", rdp::json::Value::Object());
    CHECK(LastReplyCode(replies) == "OK");
    controller = 1;
    send(2, 3, "ping", rdp::json::Value::Object());
    CHECK(LastReplyCode(replies) == "E_PERM");
    rdp::json::Value denied_download = rdp::json::Value::Object();
    denied_download.Set("url", rdp::json::Value(std::string("http://127.0.0.1:1/a")));
    denied_download.Set("sha256", rdp::json::Value(std::string(64, '0')));
    send(2, 30, "download", denied_download);
    CHECK(LastReplyCode(replies) == "E_PERM");
    rdp::json::Value denied_exec = rdp::json::Value::Object();
    denied_exec.Set("path", rdp::json::Value(std::string("a.exe")));
    send(2, 31, "exec", denied_exec);
    CHECK(LastReplyCode(replies) == "E_PERM");
    rdp::json::Value denied_shell = rdp::json::Value::Object();
    denied_shell.Set("cmd_id", rdp::json::Value(2.0));
    send(2, 32, "shell_run", denied_shell);
    CHECK(LastReplyCode(replies) == "E_PERM");
    rdp::json::Value denied_reply;
    CHECK(rdp::json::Parse(replies.back(), &denied_reply));
    const rdp::json::Value* denied_data = denied_reply.Find("data");
    CHECK(denied_data != nullptr);
    CHECK(denied_data != nullptr && static_cast<int>(denied_data->GetNumber("cmd_id")) == 2);
    send(1, 4, "shell", rdp::json::Value::Object());
    CHECK(LastReplyCode(replies) == "E_CMD");

    rdp::json::Value bad_download = rdp::json::Value::Object();
    bad_download.Set("url", rdp::json::Value(std::string()));
    bad_download.Set("sha256", rdp::json::Value(std::string()));
    send(1, 5, "download", bad_download);
    CHECK(LastReplyCode(replies) == "E_ARG");

    rdp::json::Value bad_exec = rdp::json::Value::Object();
    bad_exec.Set("path", rdp::json::Value(std::string()));
    send(1, 6, "exec", bad_exec);
    CHECK(LastReplyCode(replies) == "E_ARG");

    send(1, 7, "elevate", rdp::json::Value::Object());
    CHECK(LastReplyCode(replies) == "E_ELEVATING");
    MSG message{};
    if (PeekMessageW(&message, notify, rdp::server::kCommandElevateMessage,
                     rdp::server::kCommandElevateMessage, PM_REMOVE)) {
      delete reinterpret_cast<rdp::server::ElevateRequest*>(message.lParam);
    }

    rdp::json::Value download = rdp::json::Value::Object();
    download.Set("url", rdp::json::Value(std::string("http://127.0.0.1:1/a")));
    download.Set("sha256", rdp::json::Value(std::string(64, '0')));
    for (std::uint32_t id = 10; id < 14; ++id) {
      send(1, id, "download", download);
      CHECK(LastReplyCode(replies) == "E_ACCEPTED");
    }
    send(1, 14, "download", download);
    CHECK(LastReplyCode(replies) == "E_BUSY");
  }

  {
    // 传输占用时：download/exec/shell_run 一律 E_BUSY，且 shell 失败回执带 cmd_id
    std::vector<std::string> busy_replies;
    rdp::server::CommandServer busy_server(
        notify,
        [&](long, std::uint32_t, const std::string& json) { busy_replies.push_back(json); },
        [&]() { return controller; },
        []() {
          rdp::json::Value data = rdp::json::Value::Object();
          return data;
        },
        []() { return false; },
        []() { return true; });
    auto send_busy = [&](std::uint32_t id, const std::string& cmd,
                         const rdp::json::Value& args) {
      rdp::json::Value root = rdp::json::Value::Object();
      root.Set("v", rdp::json::Value(1.0));
      root.Set("id", rdp::json::Value(static_cast<double>(id)));
      root.Set("cmd", rdp::json::Value(cmd));
      root.Set("args", args);
      std::vector<std::string> frames;
      CHECK(rdp::channel::EncodeFrames(id, rdp::json::Serialize(root), &frames));
      busy_server.HandleFrame(1, frames.front());
    };

    rdp::json::Value download = rdp::json::Value::Object();
    download.Set("url", rdp::json::Value(std::string("http://127.0.0.1:1/a")));
    download.Set("sha256", rdp::json::Value(std::string(64, '0')));
    send_busy(60, "download", download);
    CHECK(LastReplyCode(busy_replies) == "E_BUSY");

    rdp::json::Value exec = rdp::json::Value::Object();
    exec.Set("path", rdp::json::Value(std::string("a.exe")));
    send_busy(61, "exec", exec);
    CHECK(LastReplyCode(busy_replies) == "E_BUSY");

    rdp::json::Value shell = rdp::json::Value::Object();
    shell.Set("cmd_id", rdp::json::Value(1.0));
    send_busy(62, "shell_run", shell);
    CHECK(LastReplyCode(busy_replies) == "E_BUSY");
    rdp::json::Value reply;
    CHECK(rdp::json::Parse(busy_replies.back(), &reply));
    const rdp::json::Value* data = reply.Find("data");
    CHECK(data != nullptr);
    CHECK(data != nullptr && static_cast<int>(data->GetNumber("cmd_id")) == 1);
  }

  {
    // shell 参数校验：未知命令 / ping 非法目标 / 非法 cmd_id 均在入队前拒绝
    std::vector<std::string> shell_replies;
    rdp::server::CommandServer shell_server(
        notify,
        [&](long, std::uint32_t, const std::string& json) { shell_replies.push_back(json); },
        [&]() { return controller; },
        []() {
          rdp::json::Value data = rdp::json::Value::Object();
          return data;
        },
        []() { return false; },
        []() { return false; });
    auto send_shell = [&](std::uint32_t id, double cmd_id, const std::string& target) {
      rdp::json::Value args = rdp::json::Value::Object();
      args.Set("cmd_id", rdp::json::Value(cmd_id));
      args.Set("target", rdp::json::Value(target));
      rdp::json::Value root = rdp::json::Value::Object();
      root.Set("v", rdp::json::Value(1.0));
      root.Set("id", rdp::json::Value(static_cast<double>(id)));
      root.Set("cmd", rdp::json::Value(std::string("shell_run")));
      root.Set("args", args);
      std::vector<std::string> frames;
      CHECK(rdp::channel::EncodeFrames(id, rdp::json::Serialize(root), &frames));
      shell_server.HandleFrame(1, frames.front());
    };
    send_shell(70, 999, "");
    CHECK(LastReplyCode(shell_replies) == "E_CMD");
    send_shell(71, 6, "a&calc");
    CHECK(LastReplyCode(shell_replies) == "E_ARG");
    send_shell(72, 0, "");
    CHECK(LastReplyCode(shell_replies) == "E_ARG");
  }

  if (notify != nullptr) {
    DestroyWindow(notify);
  }
}

void TestCommandClient() {
  std::vector<std::string> sent;
  std::uint32_t result_id = 0;
  bool result_ok = false;
  std::string result_code;
  rdp::client::CommandClient client(
      [&](const std::vector<std::string>& frames, std::wstring*) {
        sent = frames;
        return true;
      },
      [&](std::uint32_t id, bool ok, const std::string& code, const std::string&,
          const rdp::json::Value&) {
        result_id = id;
        result_ok = ok;
        result_code = code;
      },
      [](std::uint32_t, const std::string&, const std::string&) {});

  std::wstring error;
  CHECK(client.SendPing("", &error));
  CHECK(!sent.empty());
  rdp::channel::FrameAssembler assembler;
  std::uint32_t request_id = 0;
  std::string request_payload;
  CHECK(assembler.AddFrame(sent.front(), &request_id, &request_payload));
  rdp::json::Value request;
  CHECK(rdp::json::Parse(request_payload, &request));
  CHECK(request_id == 1);
  CHECK(request.GetString("cmd") == "ping");

  CHECK(!client.SendStatus(&error));  // 上一条未完成

  rdp::json::Value response = rdp::json::Value::Object();
  response.Set("v", rdp::json::Value(1.0));
  response.Set("id", rdp::json::Value(1.0));
  response.Set("ok", rdp::json::Value(true));
  response.Set("code", rdp::json::Value(std::string("OK")));
  response.Set("message", rdp::json::Value(std::string("pong")));
  response.Set("data", rdp::json::Value::Object());
  std::vector<std::string> response_frames;
  CHECK(rdp::channel::EncodeFrames(1, rdp::json::Serialize(response), &response_frames));
  client.OnFrame(response_frames.front());
  CHECK(result_id == 1);
  CHECK(result_ok);
  CHECK(result_code == "OK");

  CHECK(client.SendStatus(&error));
  client.OnTick(GetTickCount64() + 6000);
  CHECK(result_code == "E_TIMEOUT");
}

void TestCommandParse() {
  rdp::command::Request request;
  std::string code;
  std::string message;
  CHECK(rdp::command::ParseRequest("{\"v\":1,\"id\":3,\"cmd\":\"ping\"}", &request, &code,
                                   &message));
  CHECK(request.id == 3);
  CHECK(request.cmd == "ping");
  CHECK(request.args.is_object());

  CHECK(!rdp::command::ParseRequest("{\"v\":2,\"id\":3,\"cmd\":\"ping\"}", &request, &code,
                                    &message));
  CHECK(code == "E_VERSION");
  CHECK(!rdp::command::ParseRequest("{\"v\":1,\"id\":0,\"cmd\":\"ping\"}", &request, &code,
                                    &message));
  CHECK(code == "E_ID");
  CHECK(!rdp::command::ParseRequest("{\"v\":1,\"id\":3}", &request, &code, &message));
  CHECK(code == "E_CMD");
  CHECK(!rdp::command::ParseRequest("{\"v\":1,\"id\":3,\"cmd\":\"ping\",\"args\":[]}", &request,
                                    &code, &message));
  CHECK(code == "E_JSON");

  CHECK(rdp::command::IsKnownCommand("status"));
  CHECK(rdp::command::IsKnownCommand("download"));
  CHECK(rdp::command::IsKnownCommand("exec"));
  CHECK(rdp::command::IsKnownCommand("elevate"));
  CHECK(rdp::command::IsKnownCommand("debug_prepare"));
  CHECK(rdp::command::IsKnownCommand("debug_stop"));
  CHECK(rdp::command::IsKnownCommand("snapshot_prepare"));
  CHECK(!rdp::command::IsKnownCommand("shell"));

  rdp::json::Value data = rdp::json::Value::Object();
  data.Set("pong", rdp::json::Value(true));
  const std::string reply =
      rdp::command::MakeResponse(3, true, "OK", "done", data);
  rdp::json::Value parsed;
  CHECK(rdp::json::Parse(reply, &parsed));
  CHECK(parsed.GetNumber("id") == 3);
  CHECK(parsed.GetBool("ok"));
  CHECK(parsed.GetString("code") == "OK");
}

}  // namespace

#define RUN_TEST(fn)                       \
  do {                                     \
    std::cout << "RUN " #fn << std::endl;  \
    fn();                                  \
  } while (0)

void TestShellCommands() {
  CHECK(rdp::shell::Commands().size() == 6);
  CHECK(rdp::shell::Find(1) != nullptr);
  CHECK(rdp::shell::Find(6) != nullptr);
  CHECK(rdp::shell::Find(0) == nullptr);
  CHECK(rdp::shell::Find(99) == nullptr);

  CHECK(rdp::shell::IsValidTarget(L"192.168.1.1"));
  CHECK(rdp::shell::IsValidTarget(L"example.com"));
  CHECK(rdp::shell::IsValidTarget(L"host-1.local"));
  CHECK(!rdp::shell::IsValidTarget(L""));
  CHECK(!rdp::shell::IsValidTarget(L"a b"));
  CHECK(!rdp::shell::IsValidTarget(L"a&calc"));
  CHECK(!rdp::shell::IsValidTarget(L"a|b"));
  CHECK(!rdp::shell::IsValidTarget(L"-bad"));
  CHECK(!rdp::shell::IsValidTarget(L"bad-"));
  CHECK(!rdp::shell::IsValidTarget(L"999.1.1.1"));

  std::wstring error;
  const auto* ping = rdp::shell::Find(6);
  CHECK(ping != nullptr && ping->needs_target);
  const std::wstring line = rdp::shell::BuildCommandLine(*ping, L"127.0.0.1", &error);
  CHECK(!line.empty());
  CHECK(line.find(L"ping.exe") != std::wstring::npos);
  CHECK(line.find(L"-n 4 127.0.0.1") != std::wstring::npos);

  const auto* ipconfig = rdp::shell::Find(1);
  CHECK(ipconfig != nullptr);
  const std::wstring ipconfig_line = rdp::shell::BuildCommandLine(*ipconfig, L"", &error);
  CHECK(ipconfig_line.find(L"ipconfig.exe") != std::wstring::npos);
  CHECK(ipconfig_line.find(L"/all") != std::wstring::npos);
}

void TestR4PortValidation() {
  CHECK(rdp::r4::IsValidDebugPort(1024));
  CHECK(rdp::r4::IsValidDebugPort(4026));
  CHECK(rdp::r4::IsValidDebugPort(65535));
  CHECK(!rdp::r4::IsValidDebugPort(0));
  CHECK(!rdp::r4::IsValidDebugPort(1023));
  CHECK(!rdp::r4::IsValidDebugPort(65536));

  rdp::json::Value args = rdp::json::Value::Object();
  CHECK(rdp::r4::DebugPortFromArgs(args) == rdp::r4::kDebugPortDefault);
  args.Set("port", rdp::json::Value(5000.0));
  CHECK(rdp::r4::DebugPortFromArgs(args) == 5000);
  args.Set("port", rdp::json::Value(4000.5));
  CHECK(rdp::r4::DebugPortFromArgs(args) == 0);
  args.Set("port", rdp::json::Value(std::string("4026")));
  CHECK(rdp::r4::DebugPortFromArgs(args) == 0);
  args.Set("port", rdp::json::Value(70000.0));
  CHECK(rdp::r4::DebugPortFromArgs(args) == 0);
  args.Set("port", rdp::json::Value(1023.0));
  CHECK(rdp::r4::DebugPortFromArgs(args) == 0);
  args.Set("port", rdp::json::Value());
  CHECK(rdp::r4::DebugPortFromArgs(args) == rdp::r4::kDebugPortDefault);
}

void TestR4Bundle() {
  std::vector<rdp::r4::BundleFile> files;
  files.push_back({"screen.png", std::string("\x89PNG\r\n\x1a\n", 8)});
  files.push_back({"report.txt", "rdp-report"});
  std::string bytes;
  CHECK(rdp::r4::EncodeBundle(files, &bytes));
  CHECK(bytes.size() > 9);
  CHECK(bytes.compare(0, 9, "RDPSNAP1\n") == 0);

  std::vector<rdp::r4::BundleFile> decoded;
  CHECK(rdp::r4::DecodeBundle(bytes, &decoded));
  CHECK(decoded.size() == 2);
  CHECK(decoded[0].name == "screen.png");
  CHECK(decoded[0].data == files[0].data);
  CHECK(decoded[1].name == "report.txt");
  CHECK(decoded[1].data == "rdp-report");

  // 空文件
  CHECK(rdp::r4::EncodeBundle({{"report.txt", ""}}, &bytes));
  CHECK(rdp::r4::DecodeBundle(bytes, &decoded));
  CHECK(decoded.size() == 1);
  CHECK(decoded[0].name == "report.txt");
  CHECK(decoded[0].data.empty());

  // 白名单外名称、路径分隔符、重复名称
  CHECK(!rdp::r4::EncodeBundle({{"other.bin", "x"}}, &bytes));
  CHECK(!rdp::r4::EncodeBundle({{"..\\evil.txt", "x"}}, &bytes));
  CHECK(!rdp::r4::EncodeBundle({{"report.txt", "a"}, {"report.txt", "b"}}, &bytes));

  // 单文件超限
  const std::string too_big(static_cast<std::size_t>(rdp::r4::kBundleFileMaxBytes) + 1, 'x');
  CHECK(!rdp::r4::EncodeBundle({{"report.txt", too_big}}, &bytes));

  // magic 不符、截断、尾随数据
  CHECK(!rdp::r4::DecodeBundle("", &decoded));
  CHECK(!rdp::r4::DecodeBundle("RDPSNAP2", &decoded));
  CHECK(rdp::r4::EncodeBundle({{"report.txt", "12345"}}, &bytes));
  CHECK(!rdp::r4::DecodeBundle(bytes.substr(0, bytes.size() - 2), &decoded));
  CHECK(!rdp::r4::DecodeBundle(bytes + "x", &decoded));

  auto append_u32 = [](std::string* out, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
      out->push_back(static_cast<char>((value >> shift) & 0xFF));
    }
  };
  auto append_u64 = [](std::string* out, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
      out->push_back(static_cast<char>((value >> shift) & 0xFF));
    }
  };

  // 手工构造：路径分隔符名称
  std::string bad = "RDPSNAP1\n";
  append_u32(&bad, 1);
  append_u32(&bad, 7);
  bad += "..\\x.p";
  append_u64(&bad, 0);
  CHECK(!rdp::r4::DecodeBundle(bad, &decoded));

  // 手工构造：超长名称（>128 字节）
  bad = "RDPSNAP1\n";
  append_u32(&bad, 1);
  append_u32(&bad, 200);
  bad.append(200, 'a');
  append_u64(&bad, 0);
  CHECK(!rdp::r4::DecodeBundle(bad, &decoded));

  // 手工构造：声明大小超过剩余数据
  bad = "RDPSNAP1\n";
  append_u32(&bad, 1);
  append_u32(&bad, 10);
  bad += "report.txt";
  append_u64(&bad, 100);
  bad.append(5, 'x');
  CHECK(!rdp::r4::DecodeBundle(bad, &decoded));
}

void TestR4SnapshotSummary() {
  rdp::r4::SnapshotSummary summary;
  summary.time = "2026-11-26 19:39:52";
  summary.computer = "PC-01";
  summary.processes = 187;
  summary.errors = 3;
  CHECK(rdp::r4::FormatSnapshotSummary(summary) ==
        "快照 2026-11-26 19:39:52 | PC-01 | 进程 187 | 错误 3");

  summary.missing.push_back("screen.png");
  CHECK(rdp::r4::FormatSnapshotSummary(summary) ==
        "快照 2026-11-26 19:39:52 | PC-01 | 进程 187 | 错误 3 | 缺失 screen.png");

  rdp::r4::SnapshotSummary empty;
  CHECK(rdp::r4::FormatSnapshotSummary(empty) == "快照 - | - | 进程 0 | 错误 0");
}

void TestR4NameList() {
  CHECK(rdp::r4::JoinNames({}) == "");
  CHECK(rdp::r4::JoinNames({"screen.png"}) == "screen.png");
  CHECK(rdp::r4::JoinNames({"screen.png", "report.txt"}) == "screen.png;report.txt");
  CHECK(rdp::r4::SplitNames("").empty());
  const std::vector<std::string> names = rdp::r4::SplitNames("a;b;c");
  CHECK(names.size() == 3);
  CHECK(names[0] == "a");
  CHECK(names[2] == "c");
}

// 测试清理：拒绝空路径与盘符根，避免误删工作区；不跟随 reparse point
void RemoveTree(const std::wstring& path) {
  if (path.empty() || path.size() < 4) {
    return;
  }
  if (path.size() == 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) {
    return;
  }
  WIN32_FIND_DATAW data{};
  HANDLE find = FindFirstFileW((path + L"\\*").c_str(), &data);
  if (find != INVALID_HANDLE_VALUE) {
    do {
      const std::wstring name = data.cFileName;
      if (name == L"." || name == L"..") {
        continue;
      }
      const std::wstring child = path + L"\\" + name;
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
          RemoveDirectoryW(child.c_str());
        } else {
          DeleteFileW(child.c_str());
        }
        continue;
      }
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        RemoveTree(child);
      } else {
        DeleteFileW(child.c_str());
      }
    } while (FindNextFileW(find, &data) != FALSE);
    FindClose(find);
  }
  RemoveDirectoryW(path.c_str());
}

void TestDebugLocate() {
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring root =
      std::wstring(temp) + L"rdp_r4_locate_" + std::to_wstring(GetCurrentProcessId());
  const std::wstring tools = root + L"\\tools";
  SHCreateDirectoryExW(nullptr, tools.c_str(), nullptr);
  const std::wstring tools_exe = tools + L"\\msvsmon.exe";
  HANDLE file = CreateFileW(tools_exe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  CHECK(file != INVALID_HANDLE_VALUE);
  if (file != INVALID_HANDLE_VALUE) {
    CloseHandle(file);
  }

  SetEnvironmentVariableW(L"RDP_TEST_MSVSMON_DIR", tools.c_str());
  SetEnvironmentVariableW(L"RDP_TEST_VS_ROOT", L"");

  rdp::server::MsvsMonLocation location;
  std::wstring error;
  CHECK(rdp::server::LocateMsvsMon(true, &location, &error));
  CHECK(location.exe == tools_exe);
  CHECK(location.version.empty());

  // tools 缺失时回退 VS 目录，位数优先
  DeleteFileW(tools_exe.c_str());
  const std::wstring vs_root = root + L"\\pf";
  const std::wstring vs_x64 =
      vs_root + L"\\Microsoft Visual Studio\\2022\\Community\\Common7\\IDE\\Remote Debugger\\x64";
  const std::wstring vs_x86 =
      vs_root + L"\\Microsoft Visual Studio\\2022\\Community\\Common7\\IDE\\Remote Debugger\\x86";
  SHCreateDirectoryExW(nullptr, vs_x64.c_str(), nullptr);
  SHCreateDirectoryExW(nullptr, vs_x86.c_str(), nullptr);
  const std::wstring vs_x64_exe = vs_x64 + L"\\msvsmon.exe";
  const std::wstring vs_x86_exe = vs_x86 + L"\\msvsmon.exe";
  file = CreateFileW(vs_x64_exe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                     FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    CloseHandle(file);
  }
  file = CreateFileW(vs_x86_exe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                     FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    CloseHandle(file);
  }
  SetEnvironmentVariableW(L"RDP_TEST_VS_ROOT", vs_root.c_str());

  CHECK(rdp::server::LocateMsvsMon(true, &location, &error));
  CHECK(location.exe == vs_x64_exe);
  CHECK(location.x64);
  CHECK(rdp::server::LocateMsvsMon(false, &location, &error));
  CHECK(location.exe == vs_x86_exe);
  CHECK(!location.x64);

  // 全部缺失 → E_NOTFOUND 提示
  DeleteFileW(vs_x64_exe.c_str());
  DeleteFileW(vs_x86_exe.c_str());
  CHECK(!rdp::server::LocateMsvsMon(true, &location, &error));
  CHECK(error.find(L"rdp_tools") != std::wstring::npos);

  SetEnvironmentVariableW(L"RDP_TEST_MSVSMON_DIR", nullptr);
  SetEnvironmentVariableW(L"RDP_TEST_VS_ROOT", nullptr);
  RemoveTree(root);
}

void TestDebugStartNotFound() {
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring root =
      std::wstring(temp) + L"rdp_r4_empty_" + std::to_wstring(GetCurrentProcessId());
  RemoveDirectoryW(root.c_str());
  SHCreateDirectoryExW(nullptr, root.c_str(), nullptr);
  SetEnvironmentVariableW(L"RDP_TEST_MSVSMON_DIR", root.c_str());
  SetEnvironmentVariableW(L"RDP_TEST_VS_ROOT", root.c_str());

  const rdp::server::DebugLaunchResult result = rdp::server::StartMsvsMon(4099);
  CHECK(!result.ok);
  CHECK(result.code == "E_NOTFOUND");
  CHECK(result.message.find(L"rdp_tools") != std::wstring::npos);

  SetEnvironmentVariableW(L"RDP_TEST_MSVSMON_DIR", nullptr);
  SetEnvironmentVariableW(L"RDP_TEST_VS_ROOT", nullptr);
  RemoveDirectoryW(root.c_str());
}

void TestSnapshotCapture() {
  const rdp::server::SnapshotResult result = rdp::server::CaptureSnapshot([]() {
    rdp::server::SnapshotSessionState state;
    state.sharing = true;
    state.viewers = 2;
    state.has_controller = true;
    return state;
  });
  CHECK(result.ok);
  CHECK(result.code == "OK" || result.code == "E_PARTIAL");
  std::cout << "snapshot code=" << result.code << " size=" << result.size
            << " missing=" << rdp::r4::JoinNames(result.missing) << std::endl;
  CHECK(!result.directory.empty());
  CHECK(result.size > 0);
  CHECK(result.sha256.size() == 64);
  CHECK(!result.bundle_relative.empty());
  CHECK(result.bundle_relative.find("snapshot.rdpkg") != std::string::npos);
  CHECK(result.processes > 0);

  const std::wstring bundle_path = result.directory + L"\\snapshot.rdpkg";
  std::ifstream input(bundle_path, std::ios::binary);
  CHECK(input.is_open());
  std::string bundle_bytes((std::istreambuf_iterator<char>(input)),
                           std::istreambuf_iterator<char>());
  input.close();
  CHECK(!bundle_bytes.empty());
  CHECK(static_cast<std::uint64_t>(bundle_bytes.size()) == result.size);

  std::vector<rdp::r4::BundleFile> files;
  CHECK(rdp::r4::DecodeBundle(bundle_bytes, &files));
  CHECK(!files.empty());

  std::string report;
  std::string screen;
  for (const rdp::r4::BundleFile& item : files) {
    if (item.name == "report.txt") {
      report = item.data;
    } else if (item.name == "screen.png") {
      screen = item.data;
    }
  }
  CHECK(report.find("=== 远程桌面现场快照 ===") != std::string::npos);
  CHECK(report.find("--- 进程") != std::string::npos);
  CHECK(report.find("--- 共享会话 ---") != std::string::npos);
  CHECK(report.find("主控 2 位") != std::string::npos);
  if (result.missing.empty()) {
    CHECK(!screen.empty());
    CHECK(screen.size() > 8);
    CHECK(static_cast<unsigned char>(screen[0]) == 0x89);
    CHECK(screen.compare(1, 3, "PNG") == 0);
  }

  // 目录内应有 snapshot.rdpkg；清理本测试生成的快照目录
  RemoveTree(result.directory);
}

std::vector<std::string> g_r4_e2e_replies;

LRESULT CALLBACK R4E2eNotifyProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  (void)wparam;
  if (message == rdp::server::kCommandReplyMessage) {
    auto* reply = reinterpret_cast<rdp::server::CommandReply*>(lparam);
    if (reply != nullptr) {
      g_r4_e2e_replies.push_back(reply->json);
      delete reply;
    }
    return 0;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

rdp::json::Value R4FindReply(std::uint32_t id) {
  for (auto it = g_r4_e2e_replies.rbegin(); it != g_r4_e2e_replies.rend(); ++it) {
    rdp::json::Value value;
    if (rdp::json::Parse(*it, &value) && value.is_object() &&
        static_cast<std::uint32_t>(value.GetNumber("id")) == id) {
      return value;
    }
  }
  return rdp::json::Value::Object();
}

bool R4PumpUntilFinal(std::uint32_t id, std::uint64_t timeout_ms) {
  const ULONGLONG deadline = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < deadline) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != FALSE) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    const rdp::json::Value reply = R4FindReply(id);
    const std::string code = reply.GetString("code");
    if (!code.empty() && code != "E_ACCEPTED") {
      return true;
    }
    Sleep(20);
  }
  return false;
}

void TestR4HostE2E() {
  static bool registered = false;
  HINSTANCE instance = GetModuleHandleW(nullptr);
  constexpr wchar_t kClassName[] = L"RdpR4E2eWindow";
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = R4E2eNotifyProc;
    wc.hInstance = instance;
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    registered = true;
  }
  HWND notify =
      CreateWindowExW(0, kClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
  CHECK(notify != nullptr);
  if (notify == nullptr) {
    return;
  }
  g_r4_e2e_replies.clear();

  auto build_frame = [](std::uint32_t id, const std::string& cmd,
                        const rdp::json::Value& args) {
    rdp::json::Value root = rdp::json::Value::Object();
    root.Set("v", rdp::json::Value(1.0));
    root.Set("id", rdp::json::Value(static_cast<double>(id)));
    root.Set("cmd", rdp::json::Value(cmd));
    root.Set("args", args);
    return rdp::json::Serialize(root);
  };

  // 传输占用时 R4 指令一律 E_BUSY
  {
    std::vector<std::string> busy_replies;
    rdp::server::CommandServer busy_server(
        notify,
        [&](long, std::uint32_t, const std::string& json) { busy_replies.push_back(json); },
        []() { return 1L; },
        []() { return rdp::json::Value::Object(); },
        []() { return false; }, []() { return true; });
    auto send_busy = [&](std::uint32_t id, const std::string& cmd) {
      std::vector<std::string> frames;
      std::string error;
      CHECK(rdp::channel::EncodeFrames(id, build_frame(id, cmd, rdp::json::Value::Object()),
                                       &frames, &error));
      busy_server.HandleFrame(1, frames.front());
    };
    send_busy(1, "debug_prepare");
    CHECK(LastReplyCode(busy_replies) == "E_BUSY");
    send_busy(2, "snapshot_prepare");
    CHECK(LastReplyCode(busy_replies) == "E_BUSY");
  }

  long controller = 1;
  {
    rdp::server::CommandServer server(
        notify,
        [](long, std::uint32_t, const std::string& json) { g_r4_e2e_replies.push_back(json); },
        [&controller]() { return controller; },
        []() { return rdp::json::Value::Object(); },
        []() { return false; }, []() { return false; });
    server.SetSessionProvider([]() {
      rdp::server::SnapshotSessionState state;
      state.sharing = true;
      state.viewers = 1;
      state.has_controller = true;
      return state;
    });
    server.Start();

    auto send = [&](long attendee, std::uint32_t id, const std::string& cmd,
                    const rdp::json::Value& args) {
      std::vector<std::string> frames;
      std::string error;
      CHECK(rdp::channel::EncodeFrames(id, build_frame(id, cmd, args), &frames, &error));
      server.HandleFrame(attendee, frames.front());
    };

    rdp::json::Value bad_port = rdp::json::Value::Object();
    bad_port.Set("port", rdp::json::Value(70000.0));
    send(1, 900, "debug_prepare", bad_port);
    CHECK(LastReplyCode(g_r4_e2e_replies) == "E_ARG");

    send(2, 901, "debug_prepare", rdp::json::Value::Object());
    CHECK(LastReplyCode(g_r4_e2e_replies) == "E_PERM");

    rdp::json::Value port_args = rdp::json::Value::Object();
    port_args.Set("port", rdp::json::Value(4099.0));
    send(1, 902, "debug_prepare", port_args);
    CHECK(LastReplyCode(g_r4_e2e_replies) == "E_ACCEPTED");
    CHECK(R4PumpUntilFinal(902, 15000));
    const rdp::json::Value debug_reply = R4FindReply(902);
    const std::string debug_code = debug_reply.GetString("code");
    const rdp::json::Value* debug_data = debug_reply.Find("data");
    std::cout << "debug code=" << debug_code
              << " message=" << debug_reply.GetString("message")
              << " warning=" << (debug_data != nullptr ? debug_data->GetString("warning")
                                                       : std::string())
              << " version=" << (debug_data != nullptr ? debug_data->GetString("version")
                                                       : std::string())
              << " path=" << (debug_data != nullptr ? debug_data->GetString("path")
                                                    : std::string())
              << std::endl;
    CHECK(debug_code == "OK" || debug_code == "E_NOTFOUND" || debug_code == "E_EXEC");
    std::uint32_t msvsmon_pid = 0;
    if (debug_code == "OK") {
      const rdp::json::Value* data = debug_data;
      CHECK(data != nullptr);
      if (data != nullptr) {
        CHECK(static_cast<int>(data->GetNumber("port")) == 4099);
        CHECK(!data->GetString("version").empty());
        CHECK(!data->GetString("host").empty());
        msvsmon_pid = static_cast<std::uint32_t>(data->GetNumber("pid"));
        CHECK(msvsmon_pid != 0);
        CHECK(rdp::server::IsProcessAlive(msvsmon_pid));
      }

      send(1, 903, "debug_stop", rdp::json::Value::Object());
      CHECK(LastReplyCode(g_r4_e2e_replies) == "E_ACCEPTED");
      CHECK(R4PumpUntilFinal(903, 10000));
      const rdp::json::Value stop_reply = R4FindReply(903);
      CHECK(stop_reply.GetString("code") == "OK");
      const rdp::json::Value* stop_data = stop_reply.Find("data");
      CHECK(stop_data != nullptr && stop_data->GetBool("stopped"));
      bool alive = true;
      for (int attempt = 0; attempt < 40 && alive; ++attempt) {
        alive = rdp::server::IsProcessAlive(msvsmon_pid);
        if (alive) {
          Sleep(100);
        }
      }
      CHECK(!alive);
    }

    send(1, 904, "snapshot_prepare", rdp::json::Value::Object());
    CHECK(LastReplyCode(g_r4_e2e_replies) == "E_ACCEPTED");
    CHECK(R4PumpUntilFinal(904, 60000));
    const rdp::json::Value snapshot_reply = R4FindReply(904);
    CHECK(snapshot_reply.GetBool("ok"));
    const std::string snapshot_code = snapshot_reply.GetString("code");
    CHECK(snapshot_code == "OK" || snapshot_code == "E_PARTIAL");
    const rdp::json::Value* data = snapshot_reply.Find("data");
    CHECK(data != nullptr);
    if (data != nullptr) {
      const std::string bundle = data->GetString("bundle");
      const std::string sha = data->GetString("sha256");
      CHECK(!bundle.empty());
      CHECK(sha.size() == 64);
      CHECK(data->GetNumber("processes") > 0);

      std::wstring relative;
      for (const char c : bundle) {
        relative.push_back(c == '/' ? L'\\' : static_cast<wchar_t>(static_cast<unsigned char>(c)));
      }
      const std::wstring bundle_path = rdp::server::TransferDirectory() + L"\\" + relative;
      std::string actual;
      std::wstring hash_error;
      CHECK(rdp::crypto::Sha256FileHex(bundle_path, &actual, &hash_error));
      CHECK(_stricmp(actual.c_str(), sha.c_str()) == 0);

      std::string bytes = ReadFileBytes(bundle_path);
      CHECK(!bytes.empty());
      std::vector<rdp::r4::BundleFile> files;
      CHECK(rdp::r4::DecodeBundle(bytes, &files));
      CHECK(!files.empty());
      bool has_report = false;
      for (const rdp::r4::BundleFile& file : files) {
        if (file.name == "report.txt") {
          has_report = true;
          CHECK(file.data.find("--- 共享会话 ---") != std::string::npos);
        }
      }
      CHECK(has_report);

      const std::size_t slash = relative.find(L'\\');
      const std::wstring directory =
          rdp::server::TransferDirectory() + L"\\" + relative.substr(0, slash);
      RemoveTree(directory);
    }

    server.Stop();
  }

  DestroyWindow(notify);
}

std::vector<std::string> g_r5_e2e_replies;

LRESULT CALLBACK R5E2eNotifyProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  (void)wparam;
  if (message == rdp::server::kCommandReplyMessage) {
    auto* reply = reinterpret_cast<rdp::server::CommandReply*>(lparam);
    if (reply != nullptr) {
      g_r5_e2e_replies.push_back(reply->json);
      delete reply;
    }
    return 0;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

rdp::json::Value R5FindReply(std::uint32_t id) {
  for (auto it = g_r5_e2e_replies.rbegin(); it != g_r5_e2e_replies.rend(); ++it) {
    rdp::json::Value value;
    if (rdp::json::Parse(*it, &value) && value.is_object() &&
        static_cast<std::uint32_t>(value.GetNumber("id")) == id) {
      return value;
    }
  }
  return rdp::json::Value::Object();
}

bool R5PumpUntilFinal(std::uint32_t id, std::uint64_t timeout_ms) {
  const ULONGLONG deadline = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < deadline) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != FALSE) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    const std::string code = R5FindReply(id).GetString("code");
    if (!code.empty() && code != "E_ACCEPTED") {
      return true;
    }
    Sleep(20);
  }
  return false;
}

DWORD RunAndWait(const std::wstring& command_line, DWORD timeout_ms) {
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  std::vector<wchar_t> buffer(command_line.begin(), command_line.end());
  buffer.push_back(L'\0');
  if (CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                     nullptr, &startup, &process) == FALSE) {
    return static_cast<DWORD>(-1);
  }
  DWORD exit_code = static_cast<DWORD>(-1);
  if (WaitForSingleObject(process.hProcess, timeout_ms) == WAIT_OBJECT_0) {
    GetExitCodeProcess(process.hProcess, &exit_code);
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return exit_code;
}

std::string Utf8FromWideText(const std::wstring& text) {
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

std::wstring WideFromUtf8Text(const std::string& text) {
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0);
  if (size <= 0) {
    return {};
  }
  std::wstring result(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size);
  return result;
}

// 备份宿主 e2e：打包回执 → 校验包 → 系统解压 → 显示器列表与错误码
void TestR5HostE2E() {
  static bool registered = false;
  HINSTANCE instance = GetModuleHandleW(nullptr);
  constexpr wchar_t kClassName[] = L"RdpR5E2eWindow";
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = R5E2eNotifyProc;
    wc.hInstance = instance;
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    registered = true;
  }
  HWND notify =
      CreateWindowExW(0, kClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
  CHECK(notify != nullptr);
  if (notify == nullptr) {
    return;
  }
  g_r5_e2e_replies.clear();

  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring suffix = std::to_wstring(GetCurrentProcessId());
  const std::wstring root = std::wstring(temp) + L"rdp_r5_e2e_" + suffix;
  const std::wstring source = root + L"\\资料";
  RemoveTree(root);
  CHECK(CreateDirectoryW(root.c_str(), nullptr) != FALSE);
  CHECK(CreateDirectoryW(source.c_str(), nullptr) != FALSE);
  CHECK(CreateDirectoryW((source + L"\\sub").c_str(), nullptr) != FALSE);
  CHECK(WriteFileBytes(source + L"\\说明.txt", "备份内容"));
  CHECK(WriteFileBytes(source + L"\\sub\\empty.bin", ""));

  auto build_frame = [](std::uint32_t id, const std::string& cmd,
                        const rdp::json::Value& args) {
    rdp::json::Value root_value = rdp::json::Value::Object();
    root_value.Set("v", rdp::json::Value(1.0));
    root_value.Set("id", rdp::json::Value(static_cast<double>(id)));
    root_value.Set("cmd", rdp::json::Value(cmd));
    root_value.Set("args", args);
    return rdp::json::Serialize(root_value);
  };

  // 传输占用时 backup_prepare 返回 E_BUSY
  {
    std::vector<std::string> busy_replies;
    rdp::server::CommandServer busy_server(
        notify,
        [&](long, std::uint32_t, const std::string& json) { busy_replies.push_back(json); },
        []() { return 1L; }, []() { return rdp::json::Value::Object(); },
        []() { return false; }, []() { return true; });
    rdp::json::Value args = rdp::json::Value::Object();
    args.Set("path", rdp::json::Value(Utf8FromWideText(source)));
    std::vector<std::string> frames;
    std::string error;
    CHECK(rdp::channel::EncodeFrames(1, build_frame(1, "backup_prepare", args), &frames, &error));
    busy_server.HandleFrame(1, frames.front());
    CHECK(LastReplyCode(busy_replies) == "E_BUSY");
  }

  rdp::server::CommandServer server(
      notify,
      [](long, std::uint32_t, const std::string& json) { g_r5_e2e_replies.push_back(json); },
      []() { return 1L; }, []() { return rdp::json::Value::Object(); },
      []() { return false; }, []() { return false; });
  server.Start();

  auto send = [&](long attendee, std::uint32_t id, const std::string& cmd,
                  const rdp::json::Value& args) {
    std::vector<std::string> frames;
    std::string error;
    CHECK(rdp::channel::EncodeFrames(id, build_frame(id, cmd, args), &frames, &error));
    server.HandleFrame(attendee, frames.front());
  };

  // 显示器列表：UI 线程即时回执
  send(1, 950, "monitor_list", rdp::json::Value::Object());
  CHECK(LastReplyCode(g_r5_e2e_replies) == "OK");
  rdp::json::Value monitor_reply;
  CHECK(rdp::json::Parse(g_r5_e2e_replies.back(), &monitor_reply));
  const rdp::json::Value* monitor_data = monitor_reply.Find("data");
  CHECK(monitor_data != nullptr);
  if (monitor_data != nullptr) {
    rdp::monitor::MonitorRect virtual_rect;
    std::vector<rdp::monitor::MonitorEntry> monitors;
    CHECK(rdp::monitor::DecodeRect(monitor_data->GetString("virtual"), &virtual_rect));
    CHECK(rdp::monitor::DecodeMonitors(monitor_data->GetString("monitors"), &monitors));
    CHECK(!monitors.empty());
  }

  // 非法参数与目录不存在
  rdp::json::Value relative_args = rdp::json::Value::Object();
  relative_args.Set("path", rdp::json::Value(std::string("relative")));
  send(1, 951, "backup_prepare", relative_args);
  CHECK(LastReplyCode(g_r5_e2e_replies) == "E_ACCEPTED");
  CHECK(R5PumpUntilFinal(951, 15000));
  CHECK(R5FindReply(951).GetString("code") == "E_ARG");

  rdp::json::Value missing_args = rdp::json::Value::Object();
  missing_args.Set("path", rdp::json::Value(Utf8FromWideText(source + L"_missing")));
  send(1, 952, "backup_prepare", missing_args);
  CHECK(LastReplyCode(g_r5_e2e_replies) == "E_ACCEPTED");
  CHECK(R5PumpUntilFinal(952, 15000));
  CHECK(R5FindReply(952).GetString("code") == "E_NOTFOUND");

  // 正常备份（中文目录/子目录/空文件）
  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("path", rdp::json::Value(Utf8FromWideText(source)));
  send(1, 953, "backup_prepare", args);
  CHECK(LastReplyCode(g_r5_e2e_replies) == "E_ACCEPTED");
  CHECK(R5PumpUntilFinal(953, 60000));
  const rdp::json::Value reply = R5FindReply(953);
  CHECK(reply.GetBool("ok"));
  CHECK(reply.GetString("code") == "OK");
  const rdp::json::Value* data = reply.Find("data");
  CHECK(data != nullptr);
  std::wstring backup_directory;
  if (data != nullptr) {
    const std::string bundle = data->GetString("bundle");
    const std::string sha = data->GetString("sha256");
    CHECK(!bundle.empty());
    CHECK(sha.size() == 64);
    CHECK(static_cast<int>(data->GetNumber("files")) == 2);
    CHECK(data->GetString("partial").empty());
    CHECK(data->GetString("dir_name") == Utf8FromWideText(L"资料"));

    std::wstring relative = WideFromUtf8Text(bundle);
    std::replace(relative.begin(), relative.end(), L'/', L'\\');
    const std::wstring archive = rdp::server::TransferDirectory() + L"\\" + relative;
    CHECK(FileExists(archive));
    CHECK(static_cast<std::uint64_t>(ReadFileBytes(archive).size()) ==
          static_cast<std::uint64_t>(data->GetNumber("size")));
    std::string actual;
    std::wstring hash_error;
    CHECK(rdp::crypto::Sha256FileHex(archive, &actual, &hash_error));
    CHECK(_stricmp(actual.c_str(), sha.c_str()) == 0);

    const std::size_t slash = relative.find(L'\\');
    backup_directory = rdp::server::TransferDirectory() + L"\\" + relative.substr(0, slash);

    // 人工复核资源管理器解压时保留备份包：RDP_R5_KEEP_BACKUP=1
    wchar_t keep_flag[8]{};
    if (GetEnvironmentVariableW(L"RDP_R5_KEEP_BACKUP", keep_flag, 8) > 0 &&
        keep_flag[0] == L'1') {
      wchar_t temp_path[MAX_PATH]{};
      GetTempPathW(MAX_PATH, temp_path);
      const std::wstring keep_zip = std::wstring(temp_path) + L"rdp_r5_keep.zip";
      CHECK(CopyFileW(archive.c_str(), keep_zip.c_str(), FALSE) != FALSE);
    }

    // 系统解压校验（PowerShell Expand-Archive；Win7 回退 Shell.Application）
    const std::wstring extract = root + L"\\extract";
    CreateDirectoryW(extract.c_str(), nullptr);
    const std::wstring command =
        L"powershell.exe -NoProfile -NonInteractive -Command \"Expand-Archive -LiteralPath '" +
        archive + L"' -DestinationPath '" + extract + L"' -Force\"";
    DWORD exit_code = RunAndWait(command, 60000);
    bool extracted = exit_code == 0 && FileExists(extract + L"\\说明.txt");
    if (!extracted) {
      const std::wstring fallback =
          L"powershell.exe -NoProfile -NonInteractive -Command \"$s=New-Object -ComObject "
          L"Shell.Application; $z=$s.NameSpace('" +
          archive + L"'); $d=$s.NameSpace('" + extract +
          L"'); $d.CopyHere($z.Items(), 16); Start-Sleep -Seconds 2\"";
      RunAndWait(fallback, 60000);
      extracted = FileExists(extract + L"\\说明.txt");
    }
    if (extracted) {
      CHECK(ReadFileBytes(extract + L"\\说明.txt") == "备份内容");
      CHECK(FileExists(extract + L"\\sub\\empty.bin"));
    } else {
      std::cout << "system unzip skipped" << std::endl;
    }
    RemoveTree(extract);
  }

  server.Stop();
  if (!backup_directory.empty()) {
    RemoveTree(backup_directory);
  }
  RemoveTree(root);
  DestroyWindow(notify);
}

void TestTransferFrames() {
  const std::string payload(1500, 'x');
  const std::string frame = rdp::transfer::EncodeData(7, 2, 10, payload);
  CHECK(rdp::transfer::IsTransferMessage(frame));
  rdp::transfer::Data data;
  CHECK(rdp::transfer::ParseData(frame, &data));
  CHECK(data.xfer == 7);
  CHECK(data.seq == 2);
  CHECK(data.total == 10);
  CHECK(data.data == payload);

  CHECK(!rdp::transfer::ParseData("RD2|1|0|1|eA==", &data));
  CHECK(!rdp::transfer::ParseData("RDT1|7|10|10|eA==", &data));
  CHECK(!rdp::transfer::ParseData("RDT1|x|2|10|eA==", &data));

  const std::string ack = rdp::transfer::EncodeAck(7, 3);
  rdp::transfer::Ack ack_data;
  CHECK(rdp::transfer::ParseAck(ack, &ack_data));
  CHECK(ack_data.xfer == 7);
  CHECK(ack_data.next_seq == 3);
  CHECK(!rdp::transfer::ParseAck("RDT1A|7", &ack_data));

  const std::string end =
      rdp::transfer::EncodeEnd(7, true, "OK", "25ddf2c883e0d1958ea971d279a7e4f0");
  rdp::transfer::End end_data;
  CHECK(rdp::transfer::ParseEnd(end, &end_data));
  CHECK(end_data.xfer == 7);
  CHECK(end_data.ok);
  CHECK(end_data.code == "OK");
  CHECK(!rdp::transfer::ParseEnd("RDT1E|7|2|OK|", &end_data));

  CHECK(rdp::transfer::ChunkCount(0, 1024) == 0);
  CHECK(rdp::transfer::ChunkCount(1, 1024) == 1);
  CHECK(rdp::transfer::ChunkCount(1024, 1024) == 1);
  CHECK(rdp::transfer::ChunkCount(1025, 1024) == 2);
  CHECK(rdp::transfer::ChunkCount(10ull * 1024 * 1024, 32 * 1024) == 320);

  CHECK(rdp::transfer::IsSafeFileName(L"tool.exe"));
  CHECK(rdp::transfer::IsSafeFileName(L"日志.txt"));
  CHECK(!rdp::transfer::IsSafeFileName(L""));
  CHECK(!rdp::transfer::IsSafeFileName(L".."));
  CHECK(!rdp::transfer::IsSafeFileName(L"..\\evil.exe"));
  CHECK(!rdp::transfer::IsSafeFileName(L"a/b.exe"));
  CHECK(!rdp::transfer::IsSafeFileName(L"c:evil.exe"));
  CHECK(!rdp::transfer::IsSafeFileName(L"CON"));
  CHECK(!rdp::transfer::IsSafeFileName(L"LPT1.txt"));
  CHECK(!rdp::transfer::IsSafeFileName(L"trail.exe."));
}

rdp::json::Value JsonOrEmpty(const std::string& text) {
  rdp::json::Value value;
  if (!rdp::json::Parse(text, &value)) {
    return rdp::json::Value::Object();
  }
  return value;
}

std::string Utf8Of(const std::wstring& text) {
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

rdp::command::Request TransferCommand(std::uint32_t id, const char* cmd,
                                      const rdp::json::Value& args) {
  rdp::command::Request request;
  request.id = id;
  request.cmd = cmd;
  request.args = args;
  return request;
}

void TestTransferUploadFlow() {
  std::vector<std::string> replies;
  std::vector<std::string> raw;
  rdp::server::TransferServer server(
      [&](long, std::uint32_t, const std::string& json) { replies.push_back(json); },
      [&](long, const std::string& message, std::wstring*) {
        raw.push_back(message);
        return true;
      },
      []() { return false; });
  // 非 legacy 通道 512B 分块，覆盖多块与 ACK 收尾
  server.SetLegacyChannel(false);

  const std::string payload(1300, 'u');
  const std::string sha = rdp::crypto::Sha256Hex(payload);
  const std::wstring target = rdp::server::TransferDirectory() + L"\\unit_r3_upload.bin";
  DeleteFileW(target.c_str());
  DeleteFileW((target + L".part").c_str());

  struct Feed {
    rdp::server::TransferServer* server = nullptr;
    std::string data;
    std::size_t chunk = 0;
    std::uint32_t xfer = 0;
    std::uint32_t total = 0;
    void operator()() const {
      std::size_t offset = 0;
      std::uint32_t seq = 0;
      while (offset < data.size()) {
        const std::size_t take = (std::min)(chunk, data.size() - offset);
        server->HandleFrame(1, rdp::transfer::EncodeData(xfer, seq, total, data.substr(offset, take)));
        offset += take;
        ++seq;
      }
    }
  };

  auto begin_upload = [&](const char* name, const std::string& data, const std::string& digest) {
    rdp::json::Value args = rdp::json::Value::Object();
    args.Set("dir", rdp::json::Value(std::string("upload")));
    args.Set("name", rdp::json::Value(std::string(name)));
    args.Set("size", rdp::json::Value(static_cast<double>(data.size())));
    args.Set("sha256", rdp::json::Value(digest));
    CHECK(server.HandleCommand(1, TransferCommand(101, "transfer_begin", args)));
    const rdp::json::Value begin = JsonOrEmpty(replies.back());
    CHECK(begin.GetBool("ok"));
    const rdp::json::Value* info = begin.Find("data");
    CHECK(info != nullptr);
    Feed feed;
    feed.server = &server;
    feed.data = data;
    feed.chunk = info != nullptr ? static_cast<std::size_t>(info->GetNumber("chunk")) : 0;
    feed.xfer = info != nullptr ? static_cast<std::uint32_t>(info->GetNumber("xfer")) : 0;
    feed.total = info != nullptr ? static_cast<std::uint32_t>(info->GetNumber("total")) : 0;
    CHECK(feed.chunk == rdp::transfer::kSmallChunkBytes);
    CHECK(feed.total == rdp::transfer::ChunkCount(data.size(), feed.chunk));
    feed();
    rdp::json::Value end_args = rdp::json::Value::Object();
    end_args.Set("xfer", rdp::json::Value(static_cast<double>(feed.xfer)));
    CHECK(server.HandleCommand(1, TransferCommand(102, "transfer_end", end_args)));
    return JsonOrEmpty(replies.back()).GetString("code");
  };

  CHECK(server.receiving() == false);
  CHECK(begin_upload("unit_r3_upload.bin", payload, sha) == "OK");
  CHECK(!server.busy());
  CHECK(ReadFileBytes(target) == payload);
  rdp::transfer::Ack ack;
  bool acked = false;
  for (const auto& message : raw) {
    if (message.rfind("RDT1A|", 0) == 0 && rdp::transfer::ParseAck(message, &ack)) {
      acked = ack.next_seq == 3;
    }
  }
  CHECK(acked);

  // SHA256 不匹配时删除文件并返回 E_HASH
  CHECK(begin_upload("unit_r3_bad.bin", payload, std::string(64, '0')) == "E_HASH");
  CHECK(!server.busy());
  const std::wstring bad_target = rdp::server::TransferDirectory() + L"\\unit_r3_bad.bin";
  CHECK(GetFileAttributesW(bad_target.c_str()) == INVALID_FILE_ATTRIBUTES);

  DeleteFileW(target.c_str());
}

void TestTransferDownloadFlow() {
  std::vector<std::string> replies;
  std::vector<std::string> raw;
  rdp::server::TransferServer server(
      [&](long, std::uint32_t, const std::string& json) { replies.push_back(json); },
      [&](long, const std::string& message, std::wstring*) {
        raw.push_back(message);
        return true;
      },
      []() { return false; });
  server.SetLegacyChannel(false);

  std::wstring dir_error;
  CHECK(rdp::server::EnsureTransferDirectory(&dir_error));
  const std::wstring path = rdp::server::TransferDirectory() + L"\\unit_r3_download.bin";
  const std::string payload(1200, 'd');
  CHECK(WriteFileBytes(path, payload));

  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("dir", rdp::json::Value(std::string("download")));
  args.Set("path", rdp::json::Value(std::string("unit_r3_download.bin")));
  CHECK(server.HandleCommand(1, TransferCommand(201, "transfer_begin", args)));
  const rdp::json::Value begin = JsonOrEmpty(replies.back());
  CHECK(begin.GetBool("ok"));
  const rdp::json::Value* info = begin.Find("data");
  CHECK(info != nullptr);
  const std::uint32_t xfer =
      info != nullptr ? static_cast<std::uint32_t>(info->GetNumber("xfer")) : 0;
  const std::uint32_t total = info != nullptr ? static_cast<std::uint32_t>(info->GetNumber("total")) : 0;
  CHECK(total == 3);
  CHECK(info != nullptr && info->GetString("name") == "unit_r3_download.bin");
  CHECK(info != nullptr && info->GetString("sha256") == rdp::crypto::Sha256Hex(payload));

  std::string received;
  bool ended = false;
  for (const auto& message : raw) {
    rdp::transfer::Data data;
    if (rdp::transfer::ParseData(message, &data)) {
      CHECK(data.xfer == xfer);
      received += data.data;
      continue;
    }
    rdp::transfer::End end;
    if (rdp::transfer::ParseEnd(message, &end)) {
      ended = end.ok && end.xfer == xfer;
    }
  }
  CHECK(received == payload);
  CHECK(ended);
  CHECK(server.sending());

  rdp::json::Value end_args = rdp::json::Value::Object();
  end_args.Set("xfer", rdp::json::Value(static_cast<double>(xfer)));
  CHECK(server.HandleCommand(1, TransferCommand(202, "transfer_end", end_args)));
  CHECK(JsonOrEmpty(replies.back()).GetString("code") == "OK");
  CHECK(!server.busy());
  DeleteFileW(path.c_str());
}

void TestTransferErrors() {
  auto make_server = [](std::vector<std::string>* replies, bool command_busy) {
    auto server = std::make_unique<rdp::server::TransferServer>(
        [replies](long, std::uint32_t, const std::string& json) { replies->push_back(json); },
        [](long, const std::string&, std::wstring*) { return true; },
        [command_busy]() { return command_busy; });
    return server;
  };
  std::vector<std::string> replies;
  auto server = make_server(&replies, false);

  auto download_reply = [&](const std::string& path) {
    rdp::json::Value args = rdp::json::Value::Object();
    args.Set("dir", rdp::json::Value(std::string("download")));
    args.Set("path", rdp::json::Value(path));
    CHECK(server->HandleCommand(1, TransferCommand(301, "transfer_begin", args)));
    return JsonOrEmpty(replies.back()).GetString("code");
  };
  CHECK(download_reply("..\\..\\windows\\win.ini") == "E_PATH");
  CHECK(download_reply("unit_r3_no_such.bin") == "E_NOTFOUND");

  auto upload_reply = [&](const char* name, double size) {
    rdp::json::Value args = rdp::json::Value::Object();
    args.Set("dir", rdp::json::Value(std::string("upload")));
    args.Set("name", rdp::json::Value(std::string(name)));
    args.Set("size", rdp::json::Value(size));
    args.Set("sha256", rdp::json::Value(std::string(64, 'a')));
    CHECK(server->HandleCommand(1, TransferCommand(302, "transfer_begin", args)));
    return JsonOrEmpty(replies.back()).GetString("code");
  };
  CHECK(upload_reply("unit_zero.bin", 0) == "E_TOOBIG");
  CHECK(upload_reply("unit_big.bin", 100.0 * 1024 * 1024 + 1) == "E_TOOBIG");
  CHECK(upload_reply("..\\evil.bin", 10) == "E_PATH");

  // 没有传输时的取消
  rdp::json::Value cancel_args = rdp::json::Value::Object();
  CHECK(server->HandleCommand(1, TransferCommand(303, "transfer_cancel", cancel_args)));
  CHECK(JsonOrEmpty(replies.back()).GetString("code") == "E_CANCELLED");

  // 传输进行中再发起新传输 → E_BUSY
  CHECK(upload_reply("unit_busy.bin", 10) == "OK");
  CHECK(upload_reply("unit_busy2.bin", 10) == "E_BUSY");
  CHECK(server->HandleCommand(1, TransferCommand(304, "transfer_cancel", cancel_args)));
  CHECK(JsonOrEmpty(replies.back()).GetString("code") == "E_CANCELLED");
  CHECK(!server->busy());
  DeleteFileW((rdp::server::TransferDirectory() + L"\\unit_busy.bin.part").c_str());

  // 指令占用时拒绝传输
  std::vector<std::string> busy_replies;
  auto busy_server = make_server(&busy_replies, true);
  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("dir", rdp::json::Value(std::string("download")));
  args.Set("path", rdp::json::Value(std::string("unit_r3_download.bin")));
  CHECK(busy_server->HandleCommand(1, TransferCommand(305, "transfer_begin", args)));
  CHECK(JsonOrEmpty(busy_replies.back()).GetString("code") == "E_BUSY");

  // 主控断开：仅发起者能中止，且临时文件被清理
  std::vector<std::string> abort_replies;
  auto abort_server = make_server(&abort_replies, false);
  rdp::json::Value abort_args = rdp::json::Value::Object();
  abort_args.Set("dir", rdp::json::Value(std::string("upload")));
  abort_args.Set("name", rdp::json::Value(std::string("unit_disconnect.bin")));
  abort_args.Set("size", rdp::json::Value(10.0));
  abort_args.Set("sha256", rdp::json::Value(std::string(64, 'a')));
  CHECK(abort_server->HandleCommand(1, TransferCommand(400, "transfer_begin", abort_args)));
  CHECK(abort_server->busy());
  CHECK(!abort_server->AbortFor(2));
  CHECK(abort_server->busy());
  CHECK(abort_server->AbortFor(1));
  CHECK(!abort_server->busy());
  CHECK(GetFileAttributesW((rdp::server::TransferDirectory() + L"\\unit_disconnect.bin.part")
                               .c_str()) == INVALID_FILE_ATTRIBUTES);
}

void TestTransferTimeout() {
  std::vector<std::string> replies;
  std::vector<std::string> raw;
  rdp::server::TransferServer server(
      [&](long, std::uint32_t, const std::string& json) { replies.push_back(json); },
      [&](long, const std::string& message, std::wstring*) {
        raw.push_back(message);
        return true;
      },
      []() { return false; });

  const std::string payload(600, 't');
  const std::wstring path = rdp::server::TransferDirectory() + L"\\unit_r3_timeout.bin";
  DeleteFileW(path.c_str());
  DeleteFileW((path + L".part").c_str());

  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("dir", rdp::json::Value(std::string("upload")));
  args.Set("name", rdp::json::Value(std::string("unit_r3_timeout.bin")));
  args.Set("size", rdp::json::Value(static_cast<double>(payload.size())));
  args.Set("sha256", rdp::json::Value(rdp::crypto::Sha256Hex(payload)));
  CHECK(server.HandleCommand(1, TransferCommand(401, "transfer_begin", args)));
  CHECK(server.receiving());

  // 首块未在块超时内到达：中止、删除 .part、发 E_TIMEOUT 结束帧
  server.OnTick(GetTickCount64() + rdp::transfer::kChunkTimeoutMs + 1000);
  CHECK(!server.busy());
  CHECK(GetFileAttributesW((path + L".part").c_str()) == INVALID_FILE_ATTRIBUTES);
  CHECK(!raw.empty());
  rdp::transfer::End end;
  CHECK(rdp::transfer::ParseEnd(raw.back(), &end));
  CHECK(!end.ok);
  CHECK(end.code == "E_TIMEOUT");
}

void TestTransferAudit() {
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring root =
      std::wstring(temp) + L"rdp_audit_r3_" + std::to_wstring(GetCurrentProcessId());
  CreateDirectoryW(root.c_str(), nullptr);
  wchar_t old_appdata[MAX_PATH]{};
  const DWORD old_length = GetEnvironmentVariableW(L"APPDATA", old_appdata, MAX_PATH);
  SetEnvironmentVariableW(L"APPDATA", root.c_str());

  {
    std::vector<std::string> replies;
    rdp::server::TransferServer server(
        [&](long, std::uint32_t, const std::string& json) { replies.push_back(json); },
        [](long, const std::string&, std::wstring*) { return true; },
        []() { return false; });
    std::wstring error;
    CHECK(rdp::server::EnsureTransferDirectory(&error));

    const std::string payload(321, 'a');
    const std::wstring target = rdp::server::TransferDirectory() + L"\\unit_audit.bin";
    DeleteFileW(target.c_str());

    rdp::json::Value args = rdp::json::Value::Object();
    args.Set("dir", rdp::json::Value(std::string("upload")));
    args.Set("name", rdp::json::Value(std::string("unit_audit.bin")));
    args.Set("size", rdp::json::Value(static_cast<double>(payload.size())));
    args.Set("sha256", rdp::json::Value(rdp::crypto::Sha256Hex(payload)));
    CHECK(server.HandleCommand(1, TransferCommand(501, "transfer_begin", args)));
    const rdp::json::Value begin = JsonOrEmpty(replies.back());
    const rdp::json::Value* info = begin.Find("data");
    CHECK(info != nullptr);
    const std::uint32_t xfer =
        info != nullptr ? static_cast<std::uint32_t>(info->GetNumber("xfer")) : 0;
    server.HandleFrame(1, rdp::transfer::EncodeData(xfer, 0, 1, payload));
    rdp::json::Value end_args = rdp::json::Value::Object();
    end_args.Set("xfer", rdp::json::Value(static_cast<double>(xfer)));
    CHECK(server.HandleCommand(1, TransferCommand(502, "transfer_end", end_args)));
    DeleteFileW(target.c_str());
  }

  const std::wstring log_path = root + L"\\RemoteDesktop\\audit.log";
  const std::string text = ReadFileBytes(log_path);
  CHECK(text.find("upload") != std::string::npos);
  CHECK(text.find("OK") != std::string::npos);
  CHECK(text.find("unit_audit.bin") != std::string::npos);
  CHECK(text.find("size=321") != std::string::npos);
  CHECK(text.find("elapsed_ms=") != std::string::npos);
  CHECK(text.find("secret") == std::string::npos);

  DeleteFileW(log_path.c_str());
  RemoveDirectoryW((root + L"\\RemoteDesktop").c_str());
  RemoveDirectoryW(root.c_str());
  SetEnvironmentVariableW(L"APPDATA", old_length > 0 ? old_appdata : nullptr);
}

void TestTransferUnicodeName() {
  std::vector<std::string> replies;
  std::vector<std::string> raw;
  rdp::server::TransferServer server(
      [&](long, std::uint32_t, const std::string& json) { replies.push_back(json); },
      [&](long, const std::string& message, std::wstring*) {
        raw.push_back(message);
        return true;
      },
      []() { return false; });

  const std::string payload(777, 'n');
  const std::wstring name = L"单元测试日志.bin";
  const std::string name_utf8 = Utf8Of(name);
  const std::wstring path = rdp::server::TransferDirectory() + L"\\" + name;
  DeleteFileW(path.c_str());
  DeleteFileW((path + L".part").c_str());

  // 上传：文件名以 UTF-8 传输
  rdp::json::Value upload_args = rdp::json::Value::Object();
  upload_args.Set("dir", rdp::json::Value(std::string("upload")));
  upload_args.Set("name", rdp::json::Value(name_utf8));
  upload_args.Set("size", rdp::json::Value(static_cast<double>(payload.size())));
  upload_args.Set("sha256", rdp::json::Value(rdp::crypto::Sha256Hex(payload)));
  CHECK(server.HandleCommand(1, TransferCommand(601, "transfer_begin", upload_args)));
  const rdp::json::Value begin = JsonOrEmpty(replies.back());
  CHECK(begin.GetBool("ok"));
  const rdp::json::Value* info = begin.Find("data");
  CHECK(info != nullptr);
  const std::uint32_t xfer =
      info != nullptr ? static_cast<std::uint32_t>(info->GetNumber("xfer")) : 0;
  server.HandleFrame(1, rdp::transfer::EncodeData(xfer, 0, 1, payload));
  rdp::json::Value end_args = rdp::json::Value::Object();
  end_args.Set("xfer", rdp::json::Value(static_cast<double>(xfer)));
  CHECK(server.HandleCommand(1, TransferCommand(602, "transfer_end", end_args)));
  CHECK(JsonOrEmpty(replies.back()).GetString("code") == "OK");
  CHECK(ReadFileBytes(path) == payload);

  // 取回：回执中的 name 为 UTF-8 文件名
  raw.clear();
  rdp::json::Value download_args = rdp::json::Value::Object();
  download_args.Set("dir", rdp::json::Value(std::string("download")));
  download_args.Set("path", rdp::json::Value(name_utf8));
  CHECK(server.HandleCommand(1, TransferCommand(603, "transfer_begin", download_args)));
  const rdp::json::Value download = JsonOrEmpty(replies.back());
  CHECK(download.GetBool("ok"));
  const rdp::json::Value* download_info = download.Find("data");
  CHECK(download_info != nullptr);
  CHECK(download_info != nullptr && download_info->GetString("name") == name_utf8);
  const std::uint32_t download_xfer =
      download_info != nullptr ? static_cast<std::uint32_t>(download_info->GetNumber("xfer")) : 0;

  std::string received;
  for (const auto& message : raw) {
    rdp::transfer::Data data;
    if (rdp::transfer::ParseData(message, &data)) {
      received += data.data;
    }
  }
  CHECK(received == payload);
  rdp::json::Value download_end = rdp::json::Value::Object();
  download_end.Set("xfer", rdp::json::Value(static_cast<double>(download_xfer)));
  CHECK(server.HandleCommand(1, TransferCommand(604, "transfer_end", download_end)));
  CHECK(JsonOrEmpty(replies.back()).GetString("code") == "OK");
  DeleteFileW(path.c_str());
}

void TestTransferDownloadLimits() {
  std::vector<std::string> replies;
  rdp::server::TransferServer server(
      [&](long, std::uint32_t, const std::string& json) { replies.push_back(json); },
      [](long, const std::string&, std::wstring*) { return true; },
      []() { return false; });

  std::wstring error;
  CHECK(rdp::server::EnsureTransferDirectory(&error));
  auto begin_download = [&](const std::string& name) {
    rdp::json::Value args = rdp::json::Value::Object();
    args.Set("dir", rdp::json::Value(std::string("download")));
    args.Set("path", rdp::json::Value(name));
    CHECK(server.HandleCommand(1, TransferCommand(611, "transfer_begin", args)));
    return JsonOrEmpty(replies.back()).GetString("code");
  };

  // 空文件
  const std::wstring empty = rdp::server::TransferDirectory() + L"\\unit_empty.bin";
  DeleteFileW(empty.c_str());
  HANDLE empty_file =
      CreateFileW(empty.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                  FILE_ATTRIBUTE_NORMAL, nullptr);
  CHECK(empty_file != INVALID_HANDLE_VALUE);
  if (empty_file != INVALID_HANDLE_VALUE) {
    CloseHandle(empty_file);
  }
  CHECK(begin_download("unit_empty.bin") == "E_TOOBIG");

  // 100 MB + 1 的稀疏文件
  const std::wstring huge = rdp::server::TransferDirectory() + L"\\unit_huge.bin";
  DeleteFileW(huge.c_str());
  HANDLE huge_file =
      CreateFileW(huge.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                  nullptr);
  CHECK(huge_file != INVALID_HANDLE_VALUE);
  if (huge_file != INVALID_HANDLE_VALUE) {
    LARGE_INTEGER size{};
    size.QuadPart = static_cast<LONGLONG>(rdp::transfer::kMaxFileBytes) + 1;
    CHECK(SetFilePointerEx(huge_file, size, nullptr, FILE_BEGIN) != FALSE);
    CHECK(SetEndOfFile(huge_file) != FALSE);
    CloseHandle(huge_file);
  }
  CHECK(begin_download("unit_huge.bin") == "E_TOOBIG");

  DeleteFileW(empty.c_str());
  DeleteFileW(huge.c_str());
}

void TestR5BackupPaths() {
  // 空/相对路径
  CHECK(rdp::backup::CollectBackupFiles(L"").code == "E_ARG");
  CHECK(rdp::backup::CollectBackupFiles(L"relative_dir").code == "E_ARG");

  // 盘符根
  wchar_t system_drive[16]{};
  CHECK(GetEnvironmentVariableW(L"SystemDrive", system_drive, 16) > 0);
  CHECK(rdp::backup::CollectBackupFiles(std::wstring(system_drive) + L"\\").code == "E_ARG");

  // 系统关键目录及其子目录
  wchar_t windows[MAX_PATH]{};
  CHECK(GetWindowsDirectoryW(windows, MAX_PATH) > 0);
  CHECK(rdp::backup::CollectBackupFiles(windows).code == "E_ARG");
  CHECK(rdp::backup::CollectBackupFiles(std::wstring(windows) + L"\\System32").code == "E_ARG");
  wchar_t program_files[MAX_PATH]{};
  if (GetEnvironmentVariableW(L"ProgramFiles", program_files, MAX_PATH) > 0) {
    CHECK(rdp::backup::CollectBackupFiles(program_files).code == "E_ARG");
  }

  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring suffix = std::to_wstring(GetCurrentProcessId());

  // 目录不存在
  const std::wstring missing = std::wstring(temp) + L"rdp_r5_missing_" + suffix;
  RemoveTree(missing);
  CHECK(rdp::backup::CollectBackupFiles(missing).code == "E_NOTFOUND");

  // 普通文件不是目录
  const std::wstring file = std::wstring(temp) + L"rdp_r5_file_" + suffix + L".txt";
  CHECK(WriteFileBytes(file, "x"));
  CHECK(rdp::backup::CollectBackupFiles(file).code == "E_ARG");
  DeleteFileW(file.c_str());
}

void TestR5BackupZip() {
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring suffix = std::to_wstring(GetCurrentProcessId());
  const std::wstring root = std::wstring(temp) + L"rdp_r5_zip_" + suffix;
  RemoveTree(root);
  CHECK(CreateDirectoryW(root.c_str(), nullptr) != FALSE);
  CHECK(CreateDirectoryW((root + L"\\sub").c_str(), nullptr) != FALSE);
  CHECK(WriteFileBytes(root + L"\\a.txt", "123456789"));
  CHECK(WriteFileBytes(root + L"\\empty.bin", ""));
  CHECK(WriteFileBytes(root + L"\\sub\\中文.txt", "中文内容"));

  const rdp::backup::BackupCollect collect = rdp::backup::CollectBackupFiles(root);
  CHECK(collect.ok);
  CHECK(collect.code == "OK");
  CHECK(collect.files.size() == 3);
  CHECK(collect.total_bytes == 9 + 0 + 12);
  CHECK(collect.files[0].name == "a.txt");
  CHECK(collect.files[1].name == "empty.bin");
  CHECK(collect.files[2].name == "sub/中文.txt");

  const std::wstring zip_path = std::wstring(temp) + L"rdp_r5_zip_" + suffix + L".rdbak";
  DeleteFileW(zip_path.c_str());
  std::vector<std::string> failed;
  std::uint32_t written = 0;
  std::wstring error;
  CHECK(rdp::backup::WriteBackupZip(zip_path, collect.files, &failed, &written, &error));
  CHECK(written == 3);
  CHECK(failed.empty());

  const std::string bytes = ReadFileBytes(zip_path);
  CHECK(bytes.size() > 22);
  auto read_u16 = [&bytes](std::size_t pos) -> std::uint16_t {
    if (pos + 2 > bytes.size()) {
      return 0;
    }
    return static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[pos]) |
                                      (static_cast<unsigned char>(bytes[pos + 1]) << 8));
  };
  auto read_u32 = [&bytes](std::size_t pos) -> std::uint32_t {
    if (pos + 4 > bytes.size()) {
      return 0;
    }
    return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[pos])) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[pos + 1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[pos + 2])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[pos + 3])) << 24);
  };

  // EOCD
  const std::size_t eocd = bytes.size() - 22;
  CHECK(read_u32(eocd) == 0x06054B50u);
  CHECK(read_u16(eocd + 10) == 3);
  const std::uint32_t directory_size = read_u32(eocd + 12);
  const std::uint32_t directory_offset = read_u32(eocd + 16);
  CHECK(directory_offset + directory_size == eocd);

  struct ZipEntryInfo {
    std::string name;
    std::uint32_t crc = 0;
    std::uint32_t size = 0;
    std::uint32_t offset = 0;
    std::uint16_t flags = 0;
    std::uint16_t method = 0;
  };
  std::vector<ZipEntryInfo> entries;
  std::size_t pos = directory_offset;
  for (int index = 0; index < 3; ++index) {
    CHECK(read_u32(pos) == 0x02014B50u);
    ZipEntryInfo entry;
    entry.flags = read_u16(pos + 8);
    entry.method = read_u16(pos + 10);
    entry.crc = read_u32(pos + 16);
    entry.size = read_u32(pos + 20);
    const std::uint16_t name_size = read_u16(pos + 28);
    const std::uint16_t extra_size = read_u16(pos + 30);
    const std::uint16_t comment_size = read_u16(pos + 32);
    entry.offset = read_u32(pos + 42);
    entry.name = bytes.substr(pos + 46, name_size);
    pos += 46 + name_size + extra_size + comment_size;
    entries.push_back(std::move(entry));
  }
  CHECK(entries.size() == 3);
  CHECK(entries[0].name == "a.txt");
  CHECK(entries[1].name == "empty.bin");
  CHECK(entries[2].name == "sub/中文.txt");
  for (const ZipEntryInfo& entry : entries) {
    CHECK((entry.flags & 0x0800) != 0);
    CHECK(entry.method == 0);
    CHECK(read_u32(entry.offset) == 0x04034B50u);
    const std::uint16_t name_size = read_u16(entry.offset + 26);
    const std::uint16_t extra_size = read_u16(entry.offset + 28);
    CHECK(read_u32(entry.offset + 18) == entry.size);
    CHECK(bytes.substr(entry.offset + 30, name_size) == entry.name);
    const std::string data =
        bytes.substr(entry.offset + 30 + name_size + extra_size, entry.size);
    if (entry.name == "a.txt") {
      CHECK(data == "123456789");
      CHECK(entry.crc == 0xCBF43926u);  // zlib 已知 CRC32
    } else if (entry.name == "sub/中文.txt") {
      CHECK(data == "中文内容");
    } else if (entry.name == "empty.bin") {
      CHECK(data.empty());
      CHECK(entry.crc == 0);
    }
  }

  // 源文件消失：计入 failed，其余仍打包
  CHECK(DeleteFileW((root + L"\\a.txt").c_str()) != FALSE);
  const std::wstring zip_partial = zip_path + L".2";
  DeleteFileW(zip_partial.c_str());
  std::vector<std::string> partial;
  std::uint32_t partial_written = 0;
  CHECK(rdp::backup::WriteBackupZip(zip_partial, collect.files, &partial, &partial_written, &error));
  CHECK(partial_written == 2);
  CHECK(partial.size() == 1);
  CHECK(partial[0] == "a.txt");
  CHECK(ReadFileBytes(zip_partial).size() > 22);

  // 单文件超过 100 MB
  const std::wstring huge_root = root + L"\\huge";
  CHECK(CreateDirectoryW(huge_root.c_str(), nullptr) != FALSE);
  HANDLE huge = CreateFileW((huge_root + L"\\big.bin").c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  CHECK(huge != INVALID_HANDLE_VALUE);
  if (huge != INVALID_HANDLE_VALUE) {
    LARGE_INTEGER size{};
    size.QuadPart = static_cast<LONGLONG>(rdp::backup::kFileMaxBytes) + 1;
    CHECK(SetFilePointerEx(huge, size, nullptr, FILE_BEGIN) != FALSE);
    CHECK(SetEndOfFile(huge) != FALSE);
    CloseHandle(huge);
  }
  const rdp::backup::BackupCollect huge_collect = rdp::backup::CollectBackupFiles(huge_root);
  CHECK(!huge_collect.ok);
  CHECK(huge_collect.code == "E_TOOBIG");

  // 总量超过 98 MB（单文件未超 100 MB）
  const std::wstring total_root = root + L"\\total";
  CHECK(CreateDirectoryW(total_root.c_str(), nullptr) != FALSE);
  HANDLE total = CreateFileW((total_root + L"\\total.bin").c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  CHECK(total != INVALID_HANDLE_VALUE);
  if (total != INVALID_HANDLE_VALUE) {
    LARGE_INTEGER size{};
    size.QuadPart = static_cast<LONGLONG>(rdp::backup::kTotalMaxBytes) + 1;
    CHECK(SetFilePointerEx(total, size, nullptr, FILE_BEGIN) != FALSE);
    CHECK(SetEndOfFile(total) != FALSE);
    CloseHandle(total);
  }
  const rdp::backup::BackupCollect total_collect = rdp::backup::CollectBackupFiles(total_root);
  CHECK(!total_collect.ok);
  CHECK(total_collect.code == "E_TOOBIG");

  // 不跟随 reparse point（junction）
  const std::wstring link_root = root + L"\\links";
  CHECK(CreateDirectoryW(link_root.c_str(), nullptr) != FALSE);
  CHECK(CreateDirectoryW((link_root + L"\\target").c_str(), nullptr) != FALSE);
  CHECK(WriteFileBytes(link_root + L"\\target\\inside.txt", "x"));
  const std::wstring link = link_root + L"\\link";
  const std::wstring command =
      L"cmd.exe /c mklink /J \"" + link + L"\" \"" + link_root + L"\\target\"";
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  std::vector<wchar_t> buffer(command.begin(), command.end());
  buffer.push_back(L'\0');
  bool junction_ready = false;
  if (CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                     nullptr, &startup, &process) != FALSE) {
    WaitForSingleObject(process.hProcess, 10000);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    const DWORD attributes = GetFileAttributesW(link.c_str());
    junction_ready = attributes != INVALID_FILE_ATTRIBUTES &&
                     (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
  }
  if (junction_ready) {
    const rdp::backup::BackupCollect links = rdp::backup::CollectBackupFiles(link_root);
    CHECK(links.ok);
    CHECK(links.files.size() == 1);
    CHECK(links.files[0].name == "target/inside.txt");
    RemoveDirectoryW(link.c_str());
  } else {
    std::cout << "junction skipped" << std::endl;
  }

  DeleteFileW(zip_path.c_str());
  DeleteFileW(zip_partial.c_str());
  RemoveTree(root);
}

void TestR5BackupPrepare() {
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring suffix = std::to_wstring(GetCurrentProcessId());
  const std::wstring root = std::wstring(temp) + L"rdp_r5_prepare_" + suffix;
  RemoveTree(root);
  CHECK(CreateDirectoryW(root.c_str(), nullptr) != FALSE);
  CHECK(CreateDirectoryW((root + L"\\sub").c_str(), nullptr) != FALSE);
  CHECK(WriteFileBytes(root + L"\\a.txt", "abc"));
  CHECK(WriteFileBytes(root + L"\\sub\\中文.txt", "中文"));

  const rdp::server::BackupResult result = rdp::server::PrepareBackup(root);
  CHECK(result.ok);
  CHECK(result.code == "OK");
  CHECK(result.files == 2);
  CHECK(result.source_name == L"rdp_r5_prepare_" + suffix);
  CHECK(result.dir_name.find("rdp_r5_prepare_") == 0);
  CHECK(result.size > 0);
  CHECK(result.sha256.size() == 64);
  CHECK(!result.directory.empty());
  CHECK(result.bundle_relative.find("rdp_r5_prepare_") != std::string::npos);
  CHECK(result.bundle_relative.find(".rdbak") != std::string::npos);

  const std::wstring archive = result.directory + L"\\" + result.source_name + L".rdbak";
  CHECK(FileExists(archive));
  std::string actual;
  std::wstring error;
  CHECK(rdp::crypto::Sha256FileHex(archive, &actual, &error));
  CHECK(actual == result.sha256);
  CHECK(ReadFileBytes(archive).size() == result.size);

  // 空目录：生成空 zip（仅 EOCD）
  const std::wstring empty_root = std::wstring(temp) + L"rdp_r5_empty_" + suffix;
  RemoveTree(empty_root);
  CHECK(CreateDirectoryW(empty_root.c_str(), nullptr) != FALSE);
  const rdp::server::BackupResult empty = rdp::server::PrepareBackup(empty_root);
  CHECK(empty.ok);
  CHECK(empty.code == "OK");
  CHECK(empty.files == 0);
  CHECK(empty.size > 20);

  // 非法目录错误透传
  CHECK(rdp::server::PrepareBackup(L"relative").code == "E_ARG");
  CHECK(rdp::server::PrepareBackup(empty_root + L"_missing").code == "E_NOTFOUND");

  RemoveTree(result.directory);
  RemoveTree(empty.directory);
  RemoveTree(root);
  RemoveTree(empty_root);
}

void TestR5UniqueDestination() {
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring root =
      std::wstring(temp) + L"rdp_r5_unique_" + std::to_wstring(GetCurrentProcessId());
  RemoveTree(root);
  CHECK(CreateDirectoryW(root.c_str(), nullptr) != FALSE);

  const std::wstring first = rdp::backup::UniqueDestinationPath(root, L"资料.rdbak");
  CHECK(first == root + L"\\资料.rdbak");
  CHECK(WriteFileBytes(first, "a"));
  CHECK(rdp::backup::UniqueDestinationPath(root, L"资料.rdbak") == root + L"\\资料_1.rdbak");
  CHECK(WriteFileBytes(root + L"\\资料_1.rdbak", "b"));
  CHECK(rdp::backup::UniqueDestinationPath(root, L"资料.rdbak") == root + L"\\资料_2.rdbak");

  // 无扩展名
  CHECK(WriteFileBytes(root + L"\\backup", "x"));
  CHECK(rdp::backup::UniqueDestinationPath(root, L"backup") == root + L"\\backup_1");

  RemoveTree(root);
}

void TestR5MonitorInfo() {
  rdp::monitor::MonitorRect rect;
  rect.x = 1;
  rect.y = -2;
  rect.w = 1920;
  rect.h = 1080;
  CHECK(rdp::monitor::EncodeRect(rect) == "1,-2,1920,1080");
  rdp::monitor::MonitorRect decoded;
  CHECK(rdp::monitor::DecodeRect("1,-2,1920,1080", &decoded));
  CHECK(decoded.x == 1 && decoded.y == -2 && decoded.w == 1920 && decoded.h == 1080);
  CHECK(!rdp::monitor::DecodeRect("", &decoded));
  CHECK(!rdp::monitor::DecodeRect("1,2,3", &decoded));
  CHECK(!rdp::monitor::DecodeRect("1,2,-3,4", &decoded));
  CHECK(!rdp::monitor::DecodeRect("1,2,3,4,5", &decoded));
  CHECK(!rdp::monitor::DecodeRect("a,2,3,4", &decoded));

  std::vector<rdp::monitor::MonitorEntry> monitors;
  monitors.push_back({0, {0, 0, 1920, 1080}, true, "DISPLAY1"});
  monitors.push_back({1, {-1920, 0, 1280, 1024}, false, "DISPLAY2"});
  CHECK(rdp::monitor::EncodeMonitors(monitors) ==
        "0,0,0,1920,1080,1,DISPLAY1;1,-1920,0,1280,1024,0,DISPLAY2");
  std::vector<rdp::monitor::MonitorEntry> parsed;
  CHECK(rdp::monitor::DecodeMonitors(rdp::monitor::EncodeMonitors(monitors), &parsed));
  CHECK(parsed.size() == 2);
  CHECK(parsed[0].device == "DISPLAY1");
  CHECK(parsed[0].primary);
  CHECK(parsed[1].rect.x == -1920);
  CHECK(!parsed[1].primary);
  CHECK(rdp::monitor::DecodeMonitors("", &parsed));
  CHECK(parsed.empty());

  std::vector<rdp::monitor::MonitorEntry> odd;
  odd.push_back({0, {0, 0, 800, 600}, false, "A,B;C"});
  CHECK(rdp::monitor::EncodeMonitors(odd) == "0,0,0,800,600,0,A_B_C");

  CHECK(!rdp::monitor::DecodeMonitors("0,0,0,800,600,1", &parsed));
  CHECK(!rdp::monitor::DecodeMonitors("0,0,0,800,600,2,X", &parsed));
  CHECK(!rdp::monitor::DecodeMonitors("0,0,0,0,600,1,X", &parsed));
  CHECK(!rdp::monitor::DecodeMonitors("0,0,0,800,600,1,X;0,1,1,800,600,0,Y", &parsed));

  const rdp::monitor::MonitorLayout layout = rdp::monitor::QueryMonitors();
  CHECK(!layout.monitors.empty());
  CHECK(layout.virtual_rect.w > 0);
  CHECK(layout.virtual_rect.h > 0);
  bool primary = false;
  for (const rdp::monitor::MonitorEntry& entry : layout.monitors) {
    CHECK(entry.rect.w > 0);
    CHECK(entry.rect.h > 0);
    if (entry.primary) {
      primary = true;
    }
  }
  CHECK(primary);
  std::vector<rdp::monitor::MonitorEntry> roundtrip;
  CHECK(rdp::monitor::DecodeMonitors(rdp::monitor::EncodeMonitors(layout.monitors), &roundtrip));
  CHECK(roundtrip.size() == layout.monitors.size());

  CHECK(rdp::command::IsKnownCommand("backup_prepare"));
  CHECK(rdp::command::IsKnownCommand("monitor_list"));
  std::cout << "monitors=" << layout.monitors.size() << " virtual=" << layout.virtual_rect.w << "x"
            << layout.virtual_rect.h << std::endl;
}

void TestShellRunner() {
  rdp::server::ShellResult result =
      rdp::server::RunShellCommand(L"cmd.exe /c echo rdp-shell-ok", 5000, 4096);
  CHECK(result.ok);
  CHECK(result.code == "OK");
  CHECK(result.exit_code == 0);
  CHECK(!result.truncated);
  std::string output;
  CHECK(rdp::channel::Base64Decode(result.output_b64, &output));
  CHECK(output.find("rdp-shell-ok") != std::string::npos);

  // 输出超过上限时截断
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring big = std::wstring(temp) + L"rdp_shell_big_" +
                           std::to_wstring(GetCurrentProcessId()) + L".txt";
  std::string body;
  for (int i = 0; i < 2000; ++i) {
    body += "0123456789abcdef\r\n";
  }
  CHECK(WriteFileBytes(big, body));
  result = rdp::server::RunShellCommand(L"cmd.exe /c type \"" + big + L"\"", 5000, 4096);
  CHECK(result.ok);
  CHECK(result.truncated);
  std::string cut;
  CHECK(rdp::channel::Base64Decode(result.output_b64, &cut));
  CHECK(cut.size() <= 4096);
  DeleteFileW(big.c_str());

  // 超时终止
  const ULONGLONG started = GetTickCount64();
  result = rdp::server::RunShellCommand(L"cmd.exe /c ping -n 20 127.0.0.1", 600, 4096);
  CHECK(!result.ok);
  CHECK(result.code == "E_TIMEOUT");
  CHECK(GetTickCount64() - started < 8000);
}

int main() {
  CHECK(rdp::net::InitializeWinsock());
  RUN_TEST(TestKeyValidation);
  RUN_TEST(TestParseRegisterConnect);
  RUN_TEST(TestParseSimple);
  RUN_TEST(TestParseAttach);
  RUN_TEST(TestParseError);
  RUN_TEST(TestParseInvite);
  RUN_TEST(TestLineLimit);
  RUN_TEST(TestMakers);
  RUN_TEST(TestDpiScaling);
  RUN_TEST(TestPumpBufferConfig);
  RUN_TEST(TestLineReaderHalfPacket);
  RUN_TEST(TestLineReaderBufferedData);
  RUN_TEST(TestLineReaderRejectsTooLong);
  RUN_TEST(TestLineReaderReadExactBuffered);
  RUN_TEST(TestLineReaderReadExactSplit);
  RUN_TEST(TestLoopbackListenerAccept);
  RUN_TEST(TestAcceptTimeout);
  RUN_TEST(TestSendRecvAll);
  RUN_TEST(TestConnectFailure);
  RUN_TEST(TestPumpRelaysData);
  RUN_TEST(TestPumpInitialBuffer);
  RUN_TEST(TestPumpIdleTracking);
  RUN_TEST(TestRelaySessionRegister);
  RUN_TEST(TestRelaySessionAttach);
  RUN_TEST(TestRelaySessionReadLineIfAnyTimeout);
  RUN_TEST(TestRelaySessionViewer);
  RUN_TEST(TestRelaySessionError);
  RUN_TEST(TestRelaySessionBuffered);
  RUN_TEST(TestInvitationParse);
  RUN_TEST(TestInvitationRewrite);
  RUN_TEST(TestJsonBasic);
  RUN_TEST(TestJsonEscapes);
  RUN_TEST(TestJsonInvalid);
  RUN_TEST(TestJsonNumbers);
  RUN_TEST(TestBase64);
  RUN_TEST(TestFrames);
  RUN_TEST(TestFrameEmpty);
  RUN_TEST(TestSha256);
  RUN_TEST(TestDpapi);
  RUN_TEST(TestConfigRoundTrip);
  RUN_TEST(TestAutostartCommand);
  RUN_TEST(TestToolPaths);
  RUN_TEST(TestDownloadHttp);
  RUN_TEST(TestExecValidation);
  RUN_TEST(TestAuditLog);
  RUN_TEST(TestCommandServer);
  RUN_TEST(TestCommandClient);
  RUN_TEST(TestCommandParse);
  RUN_TEST(TestShellCommands);
  RUN_TEST(TestR4PortValidation);
  RUN_TEST(TestR4Bundle);
  RUN_TEST(TestR4SnapshotSummary);
  RUN_TEST(TestR4NameList);
  RUN_TEST(TestDebugLocate);
  RUN_TEST(TestDebugStartNotFound);
  RUN_TEST(TestSnapshotCapture);
  RUN_TEST(TestR4HostE2E);
  RUN_TEST(TestTransferFrames);
  RUN_TEST(TestTransferUploadFlow);
  RUN_TEST(TestTransferDownloadFlow);
  RUN_TEST(TestTransferErrors);
  RUN_TEST(TestTransferTimeout);
  RUN_TEST(TestTransferAudit);
  RUN_TEST(TestTransferUnicodeName);
  RUN_TEST(TestTransferDownloadLimits);
  RUN_TEST(TestR5BackupPaths);
  RUN_TEST(TestR5BackupZip);
  RUN_TEST(TestR5BackupPrepare);
  RUN_TEST(TestR5UniqueDestination);
  RUN_TEST(TestR5MonitorInfo);
  RUN_TEST(TestR5HostE2E);
  RUN_TEST(TestShellRunner);
  RUN_TEST(TestRelaySessionAgainstRealRelay);
  rdp::net::ShutdownWinsock();

  if (g_failures == 0) {
    std::cout << "All tests passed\n";
    return 0;
  }
  std::cerr << g_failures << " test(s) failed\n";
  return 1;
}
