package main

import (
	"bufio"
	"crypto/sha256"
	"crypto/tls"
	"encoding/hex"
	"errors"
	"fmt"
	"net"
	"net/http"
	"net/url"
	"regexp"
	"sort"
	"strings"
	"time"

	"github.com/hashicorp/raft"
)

var namePattern = regexp.MustCompile(`^[A-Za-z0-9_-]{1,64}$`)

func digest(b []byte) string {
	h := sha256.Sum256(b)
	return hex.EncodeToString(h[:])
}

type peer struct{ id, url, address string }
type point struct{ hash, id string }
type topology struct {
	peers map[string]peer
	ring  []point
	id    string
}

func parsePeers(spec string) (*topology, error) {
	t := &topology{peers: make(map[string]peer)}
	var canonical []string
	addresses := map[string]bool{}
	for _, entry := range strings.Split(spec, ",") {
		id, raw, ok := strings.Cut(entry, "=")
		u, err := url.Parse(raw)
		if !ok || !namePattern.MatchString(id) || err != nil ||
			(u.Scheme != "http" && u.Scheme != "https") || u.Hostname() == "" || u.Port() == "" ||
			u.User != nil || u.Path != "" || u.RawQuery != "" || u.Fragment != "" ||
			t.peers[id].id != "" || addresses[u.Host] {
			return nil, fmt.Errorf("bad or duplicate peer %q; use id=http[s]://host:port", entry)
		}
		t.peers[id] = peer{id, raw, u.Host}
		addresses[u.Host] = true
		canonical = append(canonical, entry)
		for v := 0; v < 32; v++ {
			t.ring = append(t.ring, point{digest([]byte(fmt.Sprintf("%s:%d", id, v))), id})
		}
	}
	if len(t.peers) < 3 || len(t.peers)%2 == 0 {
		return nil, errors.New("configure an odd number of at least three voters")
	}
	sort.Strings(canonical)
	t.id = digest([]byte("archivedb-cluster-v1\n" + strings.Join(canonical, "\n")))
	sort.Slice(t.ring, func(i, j int) bool { return t.ring[i].hash < t.ring[j].hash })
	return t, nil
}

// The successor of the block hash and the following distinct machines own its
// replicas. Walk farther around the ring if a preferred owner is unavailable.
func (t *topology) successors(hash string) []peer {
	start := sort.Search(len(t.ring), func(i int) bool { return t.ring[i].hash >= hash })
	var out []peer
	seen := map[string]bool{}
	for i := start; len(out) < len(t.peers); i++ {
		id := t.ring[i%len(t.ring)].id
		if !seen[id] {
			out = append(out, t.peers[id])
			seen[id] = true
		}
	}
	return out
}

// Carry Raft over the same authenticated HTTP(S) listener as block transfers.
// A successful CONNECT becomes a bidirectional Raft stream.
type streams struct {
	topology *topology
	self     peer
	token    string
	incoming chan net.Conn
	done     chan struct{}
}

type bufferedConn struct {
	net.Conn
	reader *bufio.Reader
}

func (c bufferedConn) Read(p []byte) (int, error) { return c.reader.Read(p) }

type address string

func (address) Network() string  { return "tcp" }
func (a address) String() string { return string(a) }

func (s *streams) Addr() net.Addr { return address(s.self.id) }
func (s *streams) Close() error   { close(s.done); return nil }
func (s *streams) Accept() (net.Conn, error) {
	select {
	case c := <-s.incoming:
		return c, nil
	case <-s.done:
		return nil, net.ErrClosed
	}
}

func (s *streams) Dial(id raft.ServerAddress, timeout time.Duration) (net.Conn, error) {
	p, ok := s.topology.peers[string(id)]
	if !ok {
		return nil, errors.New("unknown Raft peer")
	}
	d := net.Dialer{Timeout: timeout}
	var c net.Conn
	var err error
	if strings.HasPrefix(p.url, "https:") {
		c, err = tls.DialWithDialer(&d, "tcp", p.address, &tls.Config{MinVersion: tls.VersionTLS12})
	} else {
		c, err = d.Dial("tcp", p.address)
	}
	if err != nil {
		return nil, err
	}
	c.SetDeadline(time.Now().Add(timeout))
	_, err = fmt.Fprintf(c, "CONNECT /internal/raft HTTP/1.1\r\nHost: %s\r\nAuthorization: Bearer %s\r\nX-Archive-Cluster: %s\r\n\r\n",
		p.address, s.token, s.topology.id)
	r := bufio.NewReader(c)
	if err == nil {
		var res *http.Response
		res, err = http.ReadResponse(r, &http.Request{Method: http.MethodConnect})
		if err == nil && res.StatusCode != http.StatusOK {
			err = fmt.Errorf("Raft CONNECT: %s", res.Status)
		}
	}
	if err != nil {
		c.Close()
		return nil, err
	}
	c.SetDeadline(time.Time{})
	return bufferedConn{c, r}, nil
}

func (s *streams) acceptHTTP(w http.ResponseWriter) {
	hijacker, ok := w.(http.Hijacker)
	if !ok {
		http.Error(w, "Raft CONNECT requires HTTP/1.1", http.StatusHTTPVersionNotSupported)
		return
	}
	c, rw, err := hijacker.Hijack()
	if err != nil {
		return
	}
	c.SetDeadline(time.Time{})
	if _, err := rw.WriteString("HTTP/1.1 200 Connection Established\r\n\r\n"); err != nil || rw.Flush() != nil {
		c.Close()
		return
	}
	select {
	case s.incoming <- bufferedConn{c, rw.Reader}:
	case <-s.done:
		c.Close()
	}
}
