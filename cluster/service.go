package main

import (
	"bytes"
	"crypto/subtle"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/hashicorp/raft"
	bolt "go.etcd.io/bbolt"
)

type node struct {
	*streams
	catalog *catalog
	raft    *raft.Raft
	client  *http.Client
	writes  sync.Mutex
}

func (n *node) propose(c command) (outcome, error) {
	raw, err := json.Marshal(c)
	if err != nil {
		return outcome{}, err
	}
	f := n.raft.Apply(raw, 3*time.Second)
	if err := f.Error(); err != nil {
		return outcome{}, err
	}
	return f.Response().(outcome), nil
}

func (n *node) blockRPC(p peer, method, path string, body []byte) (int, []byte) {
	req, err := http.NewRequest(method, p.url+path, bytes.NewReader(body))
	if err != nil {
		return 0, nil
	}
	req.Header.Set("Authorization", "Bearer "+n.token)
	req.Header.Set("X-Archive-Cluster", n.topology.id)
	res, err := n.client.Do(req)
	if err != nil {
		return 0, nil
	}
	defer res.Body.Close()
	data, err := io.ReadAll(io.LimitReader(res.Body, blockSize+1))
	if err != nil {
		return 0, nil
	}
	return res.StatusCode, data
}

func (n *node) fetchBlock(h string, offline map[string]bool) ([]byte, error) {
	if data, err := n.catalog.block(h); err == nil && len(data) > 0 && digest(data) == h {
		return data, nil
	}
	for _, p := range n.topology.successors(h) {
		if p.id != n.self.id && !offline[p.id] {
			code, data := n.blockRPC(p, "GET", "/internal/block/"+h, nil)
			if code == 0 {
				offline[p.id] = true
			}
			if code == 200 && len(data) > 0 && digest(data) == h {
				return data, nil
			}
		}
	}
	return nil, errors.New("no verified replica available")
}

func (n *node) replicate(key, hash string, ticket uint64, data []byte, offline map[string]bool) error {
	path := fmt.Sprintf("/internal/block/%s?key=%s&ticket=%d", hash, key, ticket)
	copies := 0
	for _, p := range n.topology.successors(hash) {
		if offline[p.id] {
			continue
		}
		deadline := time.Now().Add(1500 * time.Millisecond)
		for {
			var status int
			if p.id == n.self.id {
				var err error
				status, err = n.catalog.putBlock(key, hash, ticket, data)
				if err != nil {
					return err
				}
			} else {
				status, _ = n.blockRPC(p, "PUT", path, data)
			}
			if status == 0 {
				offline[p.id] = true
			}
			if status == http.StatusOK {
				copies++
			}
			// A follower may have the Raft entry on disk before it applies
			// the reservation. Never count that as a durable payload receipt.
			if status != http.StatusTooEarly || time.Now().After(deadline) {
				break
			}
			time.Sleep(15 * time.Millisecond)
		}
		if copies >= len(n.topology.peers)/2+1 {
			return nil
		}
	}
	return errors.New("insufficient durable block replicas")
}

func (n *node) internalBlock(w http.ResponseWriter, r *http.Request, h string) {
	if len(h) != 64 {
		w.WriteHeader(400)
		return
	}
	switch r.Method {
	case "GET":
		data, err := n.catalog.block(h)
		if err != nil || len(data) == 0 || digest(data) != h {
			w.WriteHeader(404)
			return
		}
		w.Write(data)
	case "PUT":
		ticket, err := strconv.ParseUint(r.URL.Query().Get("ticket"), 10, 64)
		key := r.URL.Query().Get("key")
		data, readErr := io.ReadAll(http.MaxBytesReader(w, r.Body, blockSize))
		if err != nil || !namePattern.MatchString(key) || readErr != nil || len(data) == 0 || digest(data) != h {
			w.WriteHeader(400)
			return
		}
		status, err := n.catalog.putBlock(key, h, ticket, data)
		if err != nil {
			status = 503
		}
		w.WriteHeader(status)
	default:
		w.WriteHeader(405)
	}
}

func etag(version uint64) string { return fmt.Sprintf(`"%d"`, version) }

func (n *node) get(w http.ResponseWriter, r *http.Request, key string) {
	w.Header().Set("Accept-Patch", deltaType)
	// Barrier commits an entry in this term and waits for the state machine.
	// An isolated former leader cannot serve even a conditional cache hit.
	if err := n.raft.Barrier(2 * time.Second).Error(); err != nil {
		w.WriteHeader(503)
		return
	}
	rec, err := n.catalog.get(key)
	if err != nil {
		w.WriteHeader(503)
		return
	}
	w.Header().Set("ETag", etag(rec.Version))
	if !rec.Exists {
		w.WriteHeader(404)
		return
	}
	if r.Header.Get("If-None-Match") == etag(rec.Version) {
		w.WriteHeader(304)
		return
	}
	// Assemble before sending headers: a missing replica must not produce a
	// truncated successful response. Hashes always refer to immutable bytes.
	var value bytes.Buffer
	value.Grow(rec.Value.Size)
	offline := map[string]bool{}
	for _, h := range rec.Value.Blocks {
		data, err := n.fetchBlock(h, offline)
		if err != nil {
			w.WriteHeader(503)
			return
		}
		value.Write(data)
	}
	if value.Len() != rec.Value.Size {
		w.WriteHeader(503)
		return
	}
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Write(value.Bytes())
}

func respond(w http.ResponseWriter, out outcome, err error) {
	if err != nil || out.Status == 0 {
		w.WriteHeader(503)
		return
	}
	w.Header().Set("ETag", etag(out.Version))
	w.WriteHeader(out.Status)
}

func (n *node) change(w http.ResponseWriter, r *http.Request, key string) {
	match := r.Header.Get("If-Match")
	reqID := r.Header.Get("Idempotency-Key")
	if match == "" || reqID == "" {
		w.WriteHeader(428)
		return
	}
	version, err := strconv.ParseUint(strings.Trim(match, `"`), 10, 64)
	if err != nil || match != etag(version) || !namePattern.MatchString(reqID) {
		w.WriteHeader(400)
		return
	}
	isPatch := r.Method == "PATCH"
	limit := int64(maxValue)
	if isPatch {
		if r.Header.Get("Content-Type") != deltaType {
			w.WriteHeader(415)
			return
		}
		limit = maxDelta
	}
	value, err := io.ReadAll(http.MaxBytesReader(w, r.Body, limit))
	if err != nil {
		w.WriteHeader(413)
		return
	}
	exists := r.Method != "DELETE"
	if !exists && len(value) != 0 {
		w.WriteHeader(400)
		return
	}
	var write blockWrite
	if isPatch {
		var status int
		if write, status = decodeDelta(value); status != 0 {
			w.WriteHeader(status)
			return
		}
	} else {
		write = fullWrite(value)
	}
	signature := digest([]byte(r.Method + "\n" + key + "\n" + match + "\n" + digest(value)))
	prepare := command{Action: "prepare", Key: key, Request: reqID, Expected: version, Signature: signature, Exists: exists}
	n.writes.Lock()
	defer n.writes.Unlock()
	var base manifest
	if isPatch {
		var early outcome
		base, early, err = n.catalog.patchBase(prepare)
		if err == nil && early.Status != 0 {
			// A newly elected leader may still be applying its log. Receipts,
			// missing keys and version mismatches are authoritative only after a
			// quorum barrier. On the fast path the existing Raft prepare checks CAS.
			if err = n.raft.Barrier(2 * time.Second).Error(); err == nil {
				base, early, err = n.catalog.patchBase(prepare)
			}
		}
		if err != nil || early.Status != 0 {
			respond(w, early, err)
			return
		}
	}
	m, valid := write.manifest(base)
	if !valid {
		w.WriteHeader(400)
		return
	}
	prepare.Value = m
	out, err := n.propose(prepare)
	if err != nil || out.Ticket == 0 {
		respond(w, out, err)
		return
	}
	rec, err := n.catalog.get(key)
	if err != nil || rec.Pending == nil || rec.Pending.Ticket != out.Ticket {
		w.WriteHeader(503)
		return
	}
	// Existing published blocks already have durable copies. The reservation
	// pins the new set before any uploader can be acknowledged or any GC runs.
	stored := map[string]bool{}
	offline := map[string]bool{}
	for _, h := range rec.Value.Blocks {
		stored[h] = true
	}
	for _, block := range write.blocks {
		h := m.Blocks[block.index]
		if !stored[h] {
			if err := n.replicate(key, h, out.Ticket, block.data, offline); err != nil {
				n.propose(command{Action: "abort", Key: key, Ticket: out.Ticket})
				w.WriteHeader(503)
				return
			}
			stored[h] = true
		}
	}
	out, err = n.propose(command{Action: "publish", Key: key, Ticket: out.Ticket})
	respond(w, out, err)
}

func (n *node) serve(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Cache-Control", "no-store")
	if subtle.ConstantTimeCompare([]byte(r.Header.Get("Authorization")), []byte("Bearer "+n.token)) != 1 {
		w.WriteHeader(401)
		return
	}
	path := r.URL.Path
	if strings.HasPrefix(path, "/internal/") {
		if r.Header.Get("X-Archive-Cluster") != n.topology.id {
			w.WriteHeader(403)
			return
		}
		if path == "/internal/raft" && r.Method == "CONNECT" {
			n.acceptHTTP(w)
		} else if h, ok := strings.CutPrefix(path, "/internal/block/"); ok {
			n.internalBlock(w, r, h)
		} else {
			w.WriteHeader(404)
		}
		return
	}
	_, leader := n.raft.LeaderWithID()
	if path == "/v1/status" && r.Method == "GET" {
		var count int
		if err := n.catalog.db.View(func(tx *bolt.Tx) error {
			count = tx.Bucket(blobs).Stats().KeyN
			return nil
		}); err != nil {
			w.WriteHeader(503)
			return
		}
		json.NewEncoder(w).Encode(map[string]any{"id": n.self.id, "role": n.raft.State().String(),
			"leader": leader, "local_blocks": count, "applied": n.raft.AppliedIndex()})
		return
	}
	key, ok := strings.CutPrefix(path, "/v1/kv/")
	if !ok || !namePattern.MatchString(key) {
		w.WriteHeader(404)
		return
	}
	if n.raft.State() != raft.Leader {
		if p, ok := n.topology.peers[string(leader)]; ok && p.id != n.self.id {
			w.Header().Set("Location", p.url+path)
			w.WriteHeader(307)
		} else {
			w.WriteHeader(503)
		}
		return
	}
	switch r.Method {
	case "GET":
		n.get(w, r, key)
	case "PUT", "PATCH", "DELETE":
		n.change(w, r, key)
	default:
		w.WriteHeader(405)
	}
}

// Finishing a previously interrupted upload requires its original bytes. An
// idle leader instead releases the ticket; a client can retry the same ID.
func (n *node) discardAbandoned() {
	if n.raft.State() != raft.Leader || !n.writes.TryLock() {
		return
	}
	defer n.writes.Unlock()
	var abandoned []command
	err := n.catalog.db.View(func(tx *bolt.Tx) error {
		return tx.Bucket(tickets).ForEach(func(k, v []byte) error {
			abandoned = append(abandoned, command{Action: "abort", Key: string(k), Ticket: number(v)})
			return nil
		})
	})
	if err == nil {
		for _, c := range abandoned {
			n.propose(c)
		}
	}
}

// When a preferred owner rejoins, restore its missing replicas from the
// successor list. Recheck liveness in the same transaction as the local put.
func (n *node) repair() {
	var missing []string
	err := n.catalog.db.View(func(tx *bolt.Tx) error {
		c := tx.Bucket(refs).Cursor()
		for k, _ := c.First(); k != nil && len(missing) < 64; k, _ = c.Next() {
			if tx.Bucket(blobs).Get(k) != nil {
				continue
			}
			for _, p := range n.topology.successors(string(k))[:len(n.topology.peers)/2+1] {
				if p.id == n.self.id {
					missing = append(missing, string(k))
				}
			}
		}
		return nil
	})
	if err != nil {
		return
	}
	offline := map[string]bool{}
	for _, h := range missing {
		if data, err := n.fetchBlock(h, offline); err == nil {
			n.catalog.db.Update(func(tx *bolt.Tx) error {
				if tx.Bucket(refs).Get([]byte(h)) == nil {
					return nil
				}
				return tx.Bucket(blobs).Put([]byte(h), data)
			})
		}
	}
}
