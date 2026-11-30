package main

import (
	"flag"
	"log"
	"net"
	"time"
)

func main() {
	listen := flag.String("listen", ":9000", "中转监听地址")
	registerHold := flag.Duration("register-hold", 0, "保留参数：0 表示被控注册后常驻不回收")
	connectWait := flag.Duration("connect-wait", 10*time.Second, "主控等待被控分配/接入的时长")
	bufferSize := flag.Int("buffer", 65536, "双向转发缓冲区大小（字节）")
	maxViewers := flag.Int("max-viewers", 4, "同一被控端允许的同时在线主控数（1..16）")
	flag.Parse()

	listener, err := net.Listen("tcp", *listen)
	if err != nil {
		log.Fatalf("listen: %v", err)
	}

	relay := NewRelay(Config{
		RegisterHold: *registerHold,
		ConnectWait:  *connectWait,
		BufferSize:   *bufferSize,
		MaxViewers:   *maxViewers,
	})
	log.Printf("relay listening on %s", listener.Addr())
	if err := relay.Serve(listener); err != nil {
		log.Fatalf("serve: %v", err)
	}
}
