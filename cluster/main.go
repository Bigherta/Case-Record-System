package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"sort"
	"strings"
	"syscall"
	"time"

	"github.com/hashicorp/raft"
	raftbolt "github.com/hashicorp/raft-boltdb/v2"
)

func run() error {
	id := flag.String("id", "", "this node's fixed ID")
	peers := flag.String("peers", "", "same id=http[s]://host:port list on every member")
	dir := flag.String("dir", "", "private persistent directory for this voter")
	bind := flag.String("listen", "", "listen address (default: this member's advertised host:port)")
	cert := flag.String("cert", "", "server TLS certificate for an https peer")
	key := flag.String("key", "", "server TLS private key")
	flag.Parse()
	t, err := parsePeers(*peers)
	if err != nil {
		return err
	}
	self, ok := t.peers[*id]
	if !ok || *dir == "" {
		return errors.New("specify -id from -peers and a node-specific -dir")
	}
	token := os.Getenv("ARCHIVEDB_CLUSTER_TOKEN")
	if len(token) < 24 || strings.ContainsAny(token, "\r\n \t") {
		return errors.New("ARCHIVEDB_CLUSTER_TOKEN must contain at least 24 non-whitespace characters")
	}
	if (*cert == "") != (*key == "") || strings.HasPrefix(self.url, "https:") != (*cert != "") {
		return errors.New("https requires -cert and -key; use http only on a trusted private network")
	}
	if *bind == "" {
		*bind = self.address
	}
	ln, err := net.Listen("tcp", *bind)
	if err != nil {
		return err
	}
	defer ln.Close()
	if err := os.MkdirAll(*dir, 0700); err != nil {
		return err
	}
	blockFile := filepath.Join(*dir, "blocks.db")
	raftFile := filepath.Join(*dir, "raft.db")
	_, blockErr := os.Stat(blockFile)
	_, raftErr := os.Stat(raftFile)
	if os.IsNotExist(blockErr) != os.IsNotExist(raftErr) {
		return errors.New("incomplete voter directory: restore this member's blocks.db and raft.db together")
	}
	cat, err := openCatalog(blockFile, t.id+":"+self.id)
	if err != nil {
		return err
	}
	defer cat.db.Close()
	store, err := raftbolt.NewBoltStore(raftFile)
	if err != nil {
		return err
	}
	defer store.Close()
	snaps, err := raft.NewFileSnapshotStore(*dir, 2, os.Stderr)
	if err != nil {
		return err
	}
	already, err := raft.HasExistingState(store, store, snaps)
	if err != nil {
		return err
	}
	s := &streams{t, self, token, make(chan net.Conn), make(chan struct{})}
	transport := raft.NewNetworkTransport(s, 3, 2*time.Second, os.Stderr)
	defer transport.Close()
	cfg := raft.DefaultConfig()
	cfg.LocalID = raft.ServerID(self.id)
	cfg.SnapshotThreshold, cfg.TrailingLogs, cfg.SnapshotInterval = 128, 32, 5*time.Second
	cfg.LogLevel = "WARN"
	group, err := raft.NewRaft(cfg, cat, store, store, snaps, transport)
	if err != nil {
		return err
	}
	defer func() { group.Shutdown().Error() }()
	if !already {
		var conf raft.Configuration
		for id := range t.peers {
			conf.Servers = append(conf.Servers, raft.Server{ID: raft.ServerID(id), Address: raft.ServerAddress(id), Suffrage: raft.Voter})
		}
		sort.Slice(conf.Servers, func(i, j int) bool { return conf.Servers[i].ID < conf.Servers[j].ID })
		if err := group.BootstrapCluster(conf).Error(); err != nil {
			return err
		}
	}
	n := &node{streams: s, catalog: cat, raft: group, client: &http.Client{Timeout: 2 * time.Second,
		CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}}
	server := &http.Server{Handler: http.HandlerFunc(n.serve), ReadHeaderTimeout: 5 * time.Second, ReadTimeout: 60 * time.Second}
	stop, cleaned := make(chan struct{}), make(chan struct{})
	go func() {
		defer close(cleaned)
		ticker := time.NewTicker(3 * time.Second)
		defer ticker.Stop()
		for {
			select {
			case <-ticker.C:
				n.discardAbandoned()
				n.repair()
			case <-stop:
				return
			}
		}
	}()
	defer func() { close(stop); <-cleaned }()
	result := make(chan error, 1)
	go func() {
		if *cert != "" {
			result <- server.ServeTLS(ln, *cert, *key)
		} else {
			result <- server.Serve(ln)
		}
	}()
	signals := make(chan os.Signal, 1)
	signal.Notify(signals, os.Interrupt, syscall.SIGTERM)
	defer signal.Stop(signals)
	fmt.Printf("ArchiveDB voter %s at %s (%d voters)\n", *id, self.url, len(t.peers))
	select {
	case <-signals:
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		return server.Shutdown(ctx)
	case err := <-result:
		return err
	}
}

func main() {
	if err := run(); err != nil {
		log.Fatal(err)
	}
}
