package main

import (
	"bufio"
	"bytes"
	"fmt"
	"io"
	"net"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"
)

type testConn struct {
	conn net.Conn
	r    *bufio.Reader
}

func startTestRelay(t *testing.T, cfg Config) (*Relay, string) {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen: %v", err)
	}
	relay := NewRelay(cfg)
	go func() { _ = relay.Serve(ln) }()
	t.Cleanup(func() {
		_ = ln.Close()
		relay.Close()
	})
	return relay, ln.Addr().String()
}

func dialTest(t *testing.T, addr string) *testConn {
	t.Helper()
	conn, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatalf("dial: %v", err)
	}
	t.Cleanup(func() { _ = conn.Close() })
	return &testConn{conn: conn, r: bufio.NewReader(conn)}
}

func (c *testConn) write(t *testing.T, data string) {
	t.Helper()
	if _, err := io.WriteString(c.conn, data); err != nil {
		t.Fatalf("write: %v", err)
	}
}

func (c *testConn) readLine(t *testing.T) string {
	t.Helper()
	_ = c.conn.SetReadDeadline(time.Now().Add(2 * time.Second))
	line, err := c.r.ReadString('\n')
	if err != nil {
		t.Fatalf("read line: %v", err)
	}
	return strings.TrimRight(line, "\r\n")
}

func (c *testConn) readFull(t *testing.T, size int) []byte {
	t.Helper()
	_ = c.conn.SetReadDeadline(time.Now().Add(5 * time.Second))
	buf := make([]byte, size)
	if _, err := io.ReadFull(c.r, buf); err != nil {
		t.Fatalf("read payload: %v", err)
	}
	return buf
}

func (c *testConn) expectClosed(t *testing.T) {
	t.Helper()
	_ = c.conn.SetReadDeadline(time.Now().Add(time.Second))
	if _, err := c.r.ReadByte(); err == nil {
		t.Fatalf("expected connection to be closed")
	}
}

func waitPendingCount(t *testing.T, relay *Relay, want int) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if relay.waitingCount() == want {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatalf("pending = %d, want %d", relay.waitingCount(), want)
}

func testConfig() Config {
	return Config{
		ConnectWait: 200 * time.Millisecond,
		BufferSize:  4096,
		MaxViewers:  4,
	}
}

func registerServer(t *testing.T, c *testConn, key string) {
	t.Helper()
	c.write(t, "REGISTER "+key+"\n")
	if got := c.readLine(t); got != "READY" {
		t.Fatalf("register line = %q, want READY", got)
	}
}

func expectViewer(t *testing.T, server *testConn) uint32 {
	t.Helper()
	line := server.readLine(t)
	if !strings.HasPrefix(line, "VIEWER ") {
		t.Fatalf("control line = %q, want VIEWER <id>", line)
	}
	id, err := strconv.ParseUint(strings.TrimPrefix(line, "VIEWER "), 10, 32)
	if err != nil || id == 0 {
		t.Fatalf("viewer id = %q", line)
	}
	return uint32(id)
}

func connectViewer(t *testing.T, addr, key string) *testConn {
	t.Helper()
	viewer := dialTest(t, addr)
	viewer.write(t, "CONNECT "+key+"\n")
	return viewer
}

func attachViewer(t *testing.T, addr, key string, id uint32) *testConn {
	t.Helper()
	attach := dialTest(t, addr)
	attach.write(t, fmt.Sprintf("ATTACH %s %d\n", key, id))
	if got := attach.readLine(t); got != "PAIR" {
		t.Fatalf("attach line = %q, want PAIR", got)
	}
	return attach
}

// pairViewer 完成一次主控接入：CONNECT → VIEWER → ATTACH → 双方 PAIR。
func pairViewer(t *testing.T, addr, key string, server *testConn) (viewer *testConn, attach *testConn) {
	t.Helper()
	viewer = connectViewer(t, addr, key)
	id := expectViewer(t, server)
	attach = attachViewer(t, addr, key, id)
	if got := viewer.readLine(t); got != "PAIR" {
		t.Fatalf("viewer line = %q, want PAIR", got)
	}
	return viewer, attach
}

func TestPairingSuccess(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)
	registerServer(t, server, "key-1")

	viewer, attach := pairViewer(t, addr, "key-1", server)

	attach.write(t, "hello")
	if got := string(viewer.readFull(t, 5)); got != "hello" {
		t.Fatalf("viewer payload = %q, want hello", got)
	}

	viewer.write(t, "world")
	if got := string(attach.readFull(t, 5)); got != "world" {
		t.Fatalf("attach payload = %q, want world", got)
	}
}

func TestMultiViewerPairing(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)
	registerServer(t, server, "multi-key")

	viewerA, attachA := pairViewer(t, addr, "multi-key", server)
	viewerB, attachB := pairViewer(t, addr, "multi-key", server)

	attachA.write(t, "for-a")
	attachB.write(t, "for-b")
	if got := string(viewerA.readFull(t, 5)); got != "for-a" {
		t.Fatalf("viewerA payload = %q, want for-a", got)
	}
	if got := string(viewerB.readFull(t, 5)); got != "for-b" {
		t.Fatalf("viewerB payload = %q, want for-b", got)
	}

	viewerA.write(t, "from-a")
	viewerB.write(t, "from-b")
	if got := string(attachA.readFull(t, 6)); got != "from-a" {
		t.Fatalf("attachA payload = %q, want from-a", got)
	}
	if got := string(attachB.readFull(t, 6)); got != "from-b" {
		t.Fatalf("attachB payload = %q, want from-b", got)
	}
}

func TestPairingKeepsBufferedEarlyData(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)
	registerServer(t, server, "key-2")

	viewer := dialTest(t, addr)
	viewer.write(t, "CONNECT key-2\nearly")
	id := expectViewer(t, server)
	attach := attachViewer(t, addr, "key-2", id)

	if got := viewer.readLine(t); got != "PAIR" {
		t.Fatalf("viewer line = %q, want PAIR", got)
	}
	if got := string(attach.readFull(t, 5)); got != "early" {
		t.Fatalf("early payload = %q, want early", got)
	}
}

func TestClientBeforeServer(t *testing.T) {
	relay, addr := startTestRelay(t, testConfig())
	viewer := connectViewer(t, addr, "late-key")
	waitPendingCount(t, relay, 1)

	server := dialTest(t, addr)
	registerServer(t, server, "late-key")
	id := expectViewer(t, server)
	attach := attachViewer(t, addr, "late-key", id)

	if got := viewer.readLine(t); got != "PAIR" {
		t.Fatalf("viewer line = %q, want PAIR", got)
	}
	attach.write(t, "ping")
	if got := string(viewer.readFull(t, 4)); got != "ping" {
		t.Fatalf("payload = %q, want ping", got)
	}
}

func TestConnectWithoutPeer(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	client := dialTest(t, addr)

	client.write(t, "CONNECT nobody\n")
	if got := client.readLine(t); got != "ERR 404 NO_PEER" {
		t.Fatalf("line = %q, want ERR 404 NO_PEER", got)
	}
	client.expectClosed(t)
}

func TestDuplicateRegister(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server1 := dialTest(t, addr)
	server2 := dialTest(t, addr)

	registerServer(t, server1, "same-key")
	server2.write(t, "REGISTER same-key\n")
	if got := server2.readLine(t); got != "ERR 409 KEY_BUSY" {
		t.Fatalf("line = %q, want ERR 409 KEY_BUSY", got)
	}
	server2.expectClosed(t)

	viewer, attach := pairViewer(t, addr, "same-key", server1)
	attach.write(t, "ok")
	if got := string(viewer.readFull(t, 2)); got != "ok" {
		t.Fatalf("payload = %q, want ok", got)
	}
}

func TestCapacityLimit(t *testing.T) {
	cfg := testConfig()
	cfg.MaxViewers = 1
	_, addr := startTestRelay(t, cfg)
	server := dialTest(t, addr)
	registerServer(t, server, "cap-key")

	_, attach := pairViewer(t, addr, "cap-key", server)

	second := connectViewer(t, addr, "cap-key")
	if got := second.readLine(t); got != "ERR 503 SERVER_FULL" {
		t.Fatalf("line = %q, want ERR 503 SERVER_FULL", got)
	}
	second.expectClosed(t)

	attach.write(t, "still")
	// 第一个主控仍可用：数据会发到第一路 viewer，这里只验证连接未断开
	_ = attach
}

func TestAttachUnknownID(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)
	registerServer(t, server, "unknown-key")

	attach := dialTest(t, addr)
	attach.write(t, "ATTACH unknown-key 99\n")
	if got := attach.readLine(t); got != "ERR 404 NO_VIEWER" {
		t.Fatalf("line = %q, want ERR 404 NO_VIEWER", got)
	}
	attach.expectClosed(t)
}

func TestAttachTimeout(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)
	registerServer(t, server, "timeout-key")

	viewer := connectViewer(t, addr, "timeout-key")
	id := expectViewer(t, server)

	if got := viewer.readLine(t); got != "ERR 408 ATTACH_TIMEOUT" {
		t.Fatalf("line = %q, want ERR 408 ATTACH_TIMEOUT", got)
	}
	viewer.expectClosed(t)

	late := dialTest(t, addr)
	late.write(t, fmt.Sprintf("ATTACH timeout-key %d\n", id))
	if got := late.readLine(t); got != "ERR 404 NO_VIEWER" {
		t.Fatalf("late attach line = %q, want ERR 404 NO_VIEWER", got)
	}
}

func TestDuplicateAttach(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)
	registerServer(t, server, "dup-key")

	viewer := connectViewer(t, addr, "dup-key")
	id := expectViewer(t, server)
	first := attachViewer(t, addr, "dup-key", id)
	_ = viewer.readLine(t)

	second := dialTest(t, addr)
	second.write(t, fmt.Sprintf("ATTACH dup-key %d\n", id))
	if got := second.readLine(t); got != "ERR 404 NO_VIEWER" {
		t.Fatalf("second attach line = %q, want ERR 404 NO_VIEWER", got)
	}
	first.write(t, "x")
	if got := string(viewer.readFull(t, 1)); got != "x" {
		t.Fatalf("payload = %q, want x", got)
	}
}

func TestServerControlDisconnectClosesViewers(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)
	registerServer(t, server, "drop-key")

	viewerA, attachA := pairViewer(t, addr, "drop-key", server)
	viewerB, attachB := pairViewer(t, addr, "drop-key", server)

	assigned := connectViewer(t, addr, "drop-key")
	id := expectViewer(t, server)
	_ = id

	_ = server.conn.Close()

	if got := assigned.readLine(t); got != "ERR 503 SERVER_GONE" {
		t.Fatalf("assigned line = %q, want ERR 503 SERVER_GONE", got)
	}
	viewerA.expectClosed(t)
	viewerB.expectClosed(t)
	attachA.expectClosed(t)
	attachB.expectClosed(t)
}

func TestViewerDisconnectIsolation(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)
	registerServer(t, server, "iso-key")

	viewerA, attachA := pairViewer(t, addr, "iso-key", server)
	viewerB, attachB := pairViewer(t, addr, "iso-key", server)

	_ = viewerA.conn.Close()
	attachA.expectClosed(t)

	attachB.write(t, "alive")
	if got := string(viewerB.readFull(t, 5)); got != "alive" {
		t.Fatalf("viewerB payload = %q, want alive", got)
	}
}

func TestInvalidHandshake(t *testing.T) {
	cases := []struct {
		name string
		line string
		want string
	}{
		{"bad key", "REGISTER bad key\n", "ERR 400 BAD_FORMAT"},
		{"empty key", "CONNECT \n", "ERR 400 BAD_FORMAT"},
		{"unknown command", "HELLO x\n", "ERR 400 BAD_FORMAT"},
		{"attach missing id", "ATTACH key-only\n", "ERR 400 BAD_FORMAT"},
		{"attach bad id", "ATTACH key-only abc\n", "ERR 400 BAD_FORMAT"},
		{"attach zero id", "ATTACH key-only 0\n", "ERR 400 BAD_FORMAT"},
		{"too long", strings.Repeat("a", 200) + "\n", "ERR 400 BAD_FORMAT"},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, addr := startTestRelay(t, testConfig())
			conn := dialTest(t, addr)
			conn.write(t, tc.line)
			if got := conn.readLine(t); got != tc.want {
				t.Fatalf("line = %q, want %q", got, tc.want)
			}
			conn.expectClosed(t)
		})
	}
}

func TestHalfLineHandshake(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)

	server.write(t, "REG")
	time.Sleep(50 * time.Millisecond)
	server.write(t, "ISTER half-key\n")
	if got := server.readLine(t); got != "READY" {
		t.Fatalf("line = %q, want READY", got)
	}

	viewer, attach := pairViewer(t, addr, "half-key", server)
	attach.write(t, "half")
	if got := string(viewer.readFull(t, 4)); got != "half" {
		t.Fatalf("payload = %q, want half", got)
	}
}

func TestLargePayloadIsolation(t *testing.T) {
	_, addr := startTestRelay(t, testConfig())
	server := dialTest(t, addr)
	registerServer(t, server, "big-key")

	viewerA, attachA := pairViewer(t, addr, "big-key", server)
	viewerB, attachB := pairViewer(t, addr, "big-key", server)

	payloadA := bytes.Repeat([]byte{0xA5}, 1<<20)
	payloadB := bytes.Repeat([]byte{0x5A}, 1<<20)

	var wg sync.WaitGroup
	wg.Add(2)
	go func() {
		defer wg.Done()
		_, _ = viewerA.conn.Write(payloadA)
	}()
	go func() {
		defer wg.Done()
		_, _ = viewerB.conn.Write(payloadB)
	}()

	gotA := attachA.readFull(t, len(payloadA))
	gotB := attachB.readFull(t, len(payloadB))
	wg.Wait()

	if !bytes.Equal(gotA, payloadA) {
		t.Fatalf("viewer A payload mismatch")
	}
	if !bytes.Equal(gotB, payloadB) {
		t.Fatalf("viewer B payload mismatch")
	}
}
