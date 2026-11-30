package main

import (
	"bufio"
	"errors"
	"io"
	"net"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	maxLineLength    = 128
	maxKeyLength     = 64
	handshakeTimeout = 10 * time.Second
	waitPollInterval = 200 * time.Millisecond
	maxViewerLimit   = 16
)

var errLineTooLong = errors.New("handshake line too long")

// Config 控制配对等待、转发缓冲与多主控容量。
type Config struct {
	RegisterHold time.Duration
	ConnectWait  time.Duration
	BufferSize   int
	MaxViewers   int
}

func (c Config) withDefaults() Config {
	if c.RegisterHold < 0 {
		c.RegisterHold = 0
	}
	if c.ConnectWait <= 0 {
		c.ConnectWait = 10 * time.Second
	}
	if c.BufferSize <= 0 {
		c.BufferSize = 65536
	}
	if c.MaxViewers <= 0 {
		c.MaxViewers = 4
	}
	if c.MaxViewers > maxViewerLimit {
		c.MaxViewers = maxViewerLimit
	}
	return c
}

type role int

const (
	roleServer role = iota
	roleClient
	roleAttach
)

type peer struct {
	conn      net.Conn
	reader    *bufio.Reader
	role      role
	key       string
	id        uint32
	hub       *serverHub
	ready     chan struct{}
	gone      chan struct{}
	goneOnce  sync.Once
	watched   bool
	watchStop chan struct{}
	watchDone chan struct{}
}

// serverHub 表示一个已注册的被控端：控制连接常驻，另有多条 ATTACH 数据连接。
type serverHub struct {
	key      string
	conn     net.Conn
	reader   *bufio.Reader
	writeMu  sync.Mutex
	assigned map[uint32]*peer
	pairs    map[*peer]*peer
	active   int
	nextID   uint32
	maxView  int
}

func (h *serverHub) capacityUsed() int {
	return len(h.assigned) + h.active
}

// Relay 维护按密钥注册的被控端与多主控配对。
type Relay struct {
	cfg     Config
	mu      sync.Mutex
	servers map[string]*serverHub
	pending map[string][]*peer
	waiting map[*peer]bool
}

func NewRelay(cfg Config) *Relay {
	return &Relay{
		cfg:     cfg.withDefaults(),
		servers: make(map[string]*serverHub),
		pending: make(map[string][]*peer),
		waiting: make(map[*peer]bool),
	}
}

// Serve 接受连接，按密钥配对后转发字节。
func (r *Relay) Serve(ln net.Listener) error {
	for {
		conn, err := ln.Accept()
		if err != nil {
			if errors.Is(err, net.ErrClosed) {
				return nil
			}
			return err
		}
		if tcp, ok := conn.(*net.TCPConn); ok {
			_ = tcp.SetKeepAlive(true)
			_ = tcp.SetNoDelay(true)
		}
		go r.handleConn(conn)
	}
}

func (r *Relay) handleConn(conn net.Conn) {
	p := &peer{
		conn:      conn,
		reader:    bufio.NewReader(conn),
		ready:     make(chan struct{}),
		gone:      make(chan struct{}),
		watchStop: make(chan struct{}),
		watchDone: make(chan struct{}),
	}

	_ = conn.SetReadDeadline(time.Now().Add(handshakeTimeout))
	line, err := readHandshakeLine(p.reader)
	if err != nil {
		_ = sendError(conn, 400, "BAD_FORMAT")
		_ = conn.Close()
		return
	}
	_ = conn.SetReadDeadline(time.Time{})

	kind, key, viewerID, ok := parseHandshake(line)
	if !ok {
		_ = sendError(conn, 400, "BAD_FORMAT")
		_ = conn.Close()
		return
	}
	p.role = kind
	p.key = key

	switch kind {
	case roleServer:
		r.handleRegister(p)
	case roleClient:
		r.handleConnect(p)
	case roleAttach:
		r.handleAttach(p, viewerID)
	default:
		_ = sendError(conn, 400, "BAD_FORMAT")
		_ = conn.Close()
	}
}

// handleRegister：登记被控端、回 READY、派发既有的等待主控，然后常驻读控制连接。
func (r *Relay) handleRegister(p *peer) {
	r.mu.Lock()
	if _, exists := r.servers[p.key]; exists {
		r.mu.Unlock()
		_ = sendError(p.conn, 409, "KEY_BUSY")
		_ = p.conn.Close()
		return
	}
	hub := &serverHub{
		key:      p.key,
		conn:     p.conn,
		reader:   p.reader,
		assigned: make(map[uint32]*peer),
		pairs:    make(map[*peer]*peer),
		maxView:  r.cfg.MaxViewers,
	}
	r.servers[p.key] = hub
	pendings := r.pending[p.key]
	delete(r.pending, p.key)
	r.mu.Unlock()

	if err := sendLine(p.conn, "READY\n"); err != nil {
		r.dropHub(hub)
		return
	}

	for _, viewer := range pendings {
		r.assignViewer(hub, viewer)
	}

	r.watchServerControl(hub)
	r.dropHub(hub)
}

// handleConnect：为已有服务端分配编号；没有服务端时短暂排队等待注册。
func (r *Relay) handleConnect(p *peer) {
	r.mu.Lock()
	hub := r.servers[p.key]
	if hub == nil {
		r.pending[p.key] = append(r.pending[p.key], p)
		r.waiting[p] = true
		r.mu.Unlock()
		r.waitForPeer(p)
		return
	}
	if !r.assignLocked(hub, p) {
		r.mu.Unlock()
		_ = sendError(p.conn, 503, "SERVER_FULL")
		_ = p.conn.Close()
		return
	}
	r.waiting[p] = true
	r.mu.Unlock()

	if err := hub.notifyViewer(p.id); err != nil {
		r.mu.Lock()
		if hub.assigned[p.id] == p {
			delete(hub.assigned, p.id)
		}
		r.waiting[p] = false
		r.mu.Unlock()
		_ = sendError(p.conn, 503, "SERVER_GONE")
		_ = p.conn.Close()
		return
	}
	r.waitForPeer(p)
}

// handleAttach：被控端为指定编号建立数据连接，配对后进入字节转发。
func (r *Relay) handleAttach(p *peer, viewerID uint32) {
	r.mu.Lock()
	hub := r.servers[p.key]
	if hub == nil {
		r.mu.Unlock()
		_ = sendError(p.conn, 404, "NO_SERVER")
		_ = p.conn.Close()
		return
	}
	viewer := hub.assigned[viewerID]
	if viewer == nil {
		r.mu.Unlock()
		_ = sendError(p.conn, 404, "NO_VIEWER")
		_ = p.conn.Close()
		return
	}
	delete(hub.assigned, viewerID)
	viewer.hub = nil
	delete(r.waiting, viewer)
	hub.active++
	hub.pairs[p] = viewer
	r.mu.Unlock()

	r.pair(hub, p, viewer)
}

func (r *Relay) assignViewer(hub *serverHub, viewer *peer) {
	r.mu.Lock()
	if !r.waiting[viewer] {
		// 排队期间已超时或断开
		r.mu.Unlock()
		return
	}
	if !r.assignLocked(hub, viewer) {
		r.mu.Unlock()
		_ = sendError(viewer.conn, 503, "SERVER_FULL")
		viewer.goneOnce.Do(func() { close(viewer.gone) })
		_ = viewer.conn.Close()
		return
	}
	id := viewer.id
	r.mu.Unlock()

	if err := hub.notifyViewer(id); err != nil {
		r.mu.Lock()
		if hub.assigned[id] == viewer {
			delete(hub.assigned, id)
		}
		delete(r.waiting, viewer)
		r.mu.Unlock()
		_ = sendError(viewer.conn, 503, "SERVER_GONE")
		viewer.goneOnce.Do(func() { close(viewer.gone) })
		_ = viewer.conn.Close()
	}
}

// assignLocked 在持锁状态下分配编号；容量不足返回 false。
func (r *Relay) assignLocked(hub *serverHub, viewer *peer) bool {
	if hub.capacityUsed() >= hub.maxView {
		return false
	}
	hub.nextID++
	viewer.id = hub.nextID
	viewer.hub = hub
	hub.assigned[viewer.id] = viewer
	return true
}

func (h *serverHub) notifyViewer(id uint32) error {
	h.writeMu.Lock()
	defer h.writeMu.Unlock()
	return sendLine(h.conn, "VIEWER "+strconv.FormatUint(uint64(id), 10)+"\n")
}

func (r *Relay) waitForPeer(p *peer) {
	p.watched = true
	go r.watchWaiting(p)

	timer := time.NewTimer(r.cfg.ConnectWait)
	defer timer.Stop()

	select {
	case <-p.ready:
		return
	case <-p.gone:
		return
	case <-timer.C:
		r.expireWaiting(p)
	}
}

func (r *Relay) expireWaiting(p *peer) {
	r.mu.Lock()
	if !r.waiting[p] {
		r.mu.Unlock()
		return
	}
	delete(r.waiting, p)
	r.removePendingLocked(p)
	assigned := p.hub != nil
	if assigned {
		if p.hub.assigned[p.id] == p {
			delete(p.hub.assigned, p.id)
		}
		p.hub = nil
	}
	r.mu.Unlock()

	if assigned {
		_ = sendError(p.conn, 408, "ATTACH_TIMEOUT")
	} else {
		_ = sendError(p.conn, 404, "NO_PEER")
	}
	p.goneOnce.Do(func() { close(p.gone) })
	_ = p.conn.Close()
}

func (r *Relay) removePendingLocked(p *peer) {
	items := r.pending[p.key]
	if len(items) == 0 {
		return
	}
	kept := items[:0]
	for _, item := range items {
		if item != p {
			kept = append(kept, item)
		}
	}
	if len(kept) == 0 {
		delete(r.pending, p.key)
	} else {
		r.pending[p.key] = kept
	}
}

// watchWaiting 用 Peek 检测等待中的连接是否被对端关闭，不消费数据。
func (r *Relay) watchWaiting(p *peer) {
	defer close(p.watchDone)

	for {
		select {
		case <-p.watchStop:
			return
		default:
		}

		_ = p.conn.SetReadDeadline(time.Now().Add(waitPollInterval))
		if _, err := p.reader.Peek(1); err == nil {
			// 提前到达的数据保留在缓冲区；继续监视连接是否断开
			time.Sleep(waitPollInterval)
			r.mu.Lock()
			still := r.waiting[p]
			r.mu.Unlock()
			if !still {
				return
			}
			continue
		} else if netErr, ok := err.(net.Error); ok && netErr.Timeout() {
			r.mu.Lock()
			still := r.waiting[p]
			r.mu.Unlock()
			if !still {
				return
			}
			continue
		} else {
			r.dropWaitingPeer(p)
			return
		}
	}
}

func (r *Relay) dropWaitingPeer(p *peer) {
	r.mu.Lock()
	if !r.waiting[p] {
		r.mu.Unlock()
		return
	}
	delete(r.waiting, p)
	r.removePendingLocked(p)
	if p.hub != nil {
		if p.hub.assigned[p.id] == p {
			delete(p.hub.assigned, p.id)
		}
		p.hub = nil
	}
	r.mu.Unlock()
	_ = p.conn.Close()
}

func (r *Relay) stopWatcher(p *peer) {
	if !p.watched {
		return
	}
	select {
	case <-p.watchDone:
	default:
		close(p.watchStop)
		<-p.watchDone
	}
	_ = p.conn.SetReadDeadline(time.Time{})
}

func (r *Relay) pair(hub *serverHub, attach, viewer *peer) {
	r.stopWatcher(viewer)
	_ = viewer.conn.SetReadDeadline(time.Time{})
	_ = attach.conn.SetReadDeadline(time.Time{})

	if err := sendLine(attach.conn, "PAIR\n"); err != nil {
		r.finishPair(hub, attach, viewer)
		return
	}
	if err := sendLine(viewer.conn, "PAIR\n"); err != nil {
		r.finishPair(hub, attach, viewer)
		return
	}
	close(viewer.ready)

	r.pump(attach, viewer)
	r.finishPair(hub, attach, viewer)
}

func (r *Relay) finishPair(hub *serverHub, attach, viewer *peer) {
	_ = attach.conn.Close()
	_ = viewer.conn.Close()

	r.mu.Lock()
	delete(hub.pairs, attach)
	if hub.active > 0 {
		hub.active--
	}
	r.mu.Unlock()
}

func (r *Relay) pump(a, b *peer) {
	done := make(chan struct{}, 2)

	copyOne := func(dst net.Conn, src *bufio.Reader) {
		buf := make([]byte, r.cfg.BufferSize)
		_, _ = io.CopyBuffer(dst, src, buf)
		done <- struct{}{}
	}

	go copyOne(b.conn, a.reader)
	go copyOne(a.conn, b.reader)

	<-done
	_ = a.conn.Close()
	_ = b.conn.Close()
	<-done
}

// watchServerControl 保持控制连接常驻；服务端不发送业务数据。
func (r *Relay) watchServerControl(hub *serverHub) {
	for {
		_ = hub.conn.SetReadDeadline(time.Now().Add(waitPollInterval))
		_, err := hub.reader.Peek(1)
		if err == nil {
			// 服务端不应在控制连接发送数据；丢弃并继续等待
			_, _ = hub.reader.Discard(1)
			continue
		}
		if netErr, ok := err.(net.Error); ok && netErr.Timeout() {
			r.mu.Lock()
			alive := r.servers[hub.key] == hub
			r.mu.Unlock()
			if !alive {
				return
			}
			continue
		}
		return
	}
}

// dropHub 关闭该被控端下所有等待与已配对的主控连接。
func (r *Relay) dropHub(hub *serverHub) {
	r.mu.Lock()
	if r.servers[hub.key] == hub {
		delete(r.servers, hub.key)
	}
	assigned := make([]*peer, 0, len(hub.assigned))
	for _, viewer := range hub.assigned {
		delete(r.waiting, viewer)
		viewer.hub = nil
		assigned = append(assigned, viewer)
	}
	hub.assigned = make(map[uint32]*peer)
	pairs := hub.pairs
	hub.pairs = make(map[*peer]*peer)
	hub.active = 0
	r.mu.Unlock()

	_ = hub.conn.Close()
	for _, viewer := range assigned {
		_ = sendError(viewer.conn, 503, "SERVER_GONE")
		viewer.goneOnce.Do(func() { close(viewer.gone) })
		_ = viewer.conn.Close()
	}
	for attach, viewer := range pairs {
		_ = attach.conn.Close()
		_ = viewer.conn.Close()
	}
}

// Close 关闭所有等待中的连接。
func (r *Relay) Close() {
	r.mu.Lock()
	peers := make([]*peer, 0, len(r.waiting))
	for p := range r.waiting {
		peers = append(peers, p)
	}
	r.pending = make(map[string][]*peer)
	r.waiting = make(map[*peer]bool)
	hubs := make([]*serverHub, 0, len(r.servers))
	for _, hub := range r.servers {
		hubs = append(hubs, hub)
	}
	r.mu.Unlock()

	for _, p := range peers {
		p.goneOnce.Do(func() { close(p.gone) })
		_ = p.conn.Close()
	}
	for _, hub := range hubs {
		r.dropHub(hub)
	}
}

func (r *Relay) waitingCount() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.pending)
}

func readHandshakeLine(reader *bufio.Reader) (string, error) {
	line := make([]byte, 0, maxLineLength)
	for {
		b, err := reader.ReadByte()
		if err != nil {
			return "", err
		}
		if b == '\n' {
			break
		}
		if len(line) >= maxLineLength {
			for {
				next, err := reader.ReadByte()
				if err != nil {
					return "", err
				}
				if next == '\n' {
					return "", errLineTooLong
				}
			}
		}
		line = append(line, b)
	}
	return strings.TrimSuffix(string(line), "\r"), nil
}

// parseHandshake 解析 REGISTER / CONNECT / ATTACH 三类首行。
func parseHandshake(line string) (role, string, uint32, bool) {
	switch {
	case strings.HasPrefix(line, "REGISTER "):
		key := strings.TrimPrefix(line, "REGISTER ")
		return roleServer, key, 0, validKey(key)
	case strings.HasPrefix(line, "CONNECT "):
		key := strings.TrimPrefix(line, "CONNECT ")
		return roleClient, key, 0, validKey(key)
	case strings.HasPrefix(line, "ATTACH "):
		rest := strings.TrimPrefix(line, "ATTACH ")
		sep := strings.IndexByte(rest, ' ')
		if sep <= 0 {
			return role(0), "", 0, false
		}
		key := rest[:sep]
		id, err := strconv.ParseUint(rest[sep+1:], 10, 32)
		if err != nil || id == 0 || !validKey(key) {
			return role(0), "", 0, false
		}
		return roleAttach, key, uint32(id), true
	default:
		return role(0), "", 0, false
	}
}

func validKey(key string) bool {
	if len(key) == 0 || len(key) > maxKeyLength {
		return false
	}
	for i := 0; i < len(key); i++ {
		c := key[i]
		if (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			(c >= '0' && c <= '9') || c == '_' || c == '-' {
			continue
		}
		return false
	}
	return true
}

func sendLine(conn net.Conn, line string) error {
	_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
	_, err := io.WriteString(conn, line)
	_ = conn.SetWriteDeadline(time.Time{})
	return err
}

func sendError(conn net.Conn, code int, text string) error {
	return sendLine(conn, "ERR "+strconv.Itoa(code)+" "+text+"\n")
}
