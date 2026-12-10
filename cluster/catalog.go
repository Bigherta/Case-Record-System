package main

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"log"
	"net/http"
	"time"

	"github.com/hashicorp/raft"
	bolt "go.etcd.io/bbolt"
)

const blockSize = 4096
const maxValue = 32 << 20

var (
	meta     = []byte("meta")
	records  = []byte("records")
	receipts = []byte("receipts")
	refs     = []byte("references")
	tickets  = []byte("active uploads")
	blobs    = []byte("local blocks")
	applied  = []byte("applied index")
)

type manifest struct {
	Size   int      `json:"size"`
	Blocks []string `json:"blocks,omitempty"`
}

type intent struct {
	Ticket    uint64
	Request   string
	Signature string
	Exists    bool
	Value     manifest
}

type record struct {
	Version uint64
	Exists  bool
	Value   manifest
	Pending *intent `json:",omitempty"`
}

type command struct {
	Action, Key, Request, Signature string
	Expected, Ticket                uint64
	Exists                          bool
	Value                           manifest
}

type receipt struct {
	Signature string
	Version   uint64
}

type outcome struct {
	Status  int
	Version uint64
	Ticket  uint64
}

type catalog struct{ db *bolt.DB }

func openCatalog(path, identity string) (*catalog, error) {
	db, err := bolt.Open(path, 0600, &bolt.Options{Timeout: time.Second})
	if err != nil {
		return nil, err
	}
	err = db.Update(func(tx *bolt.Tx) error {
		for _, b := range [][]byte{meta, records, receipts, refs, blobs, tickets} {
			if _, err := tx.CreateBucketIfNotExists(b); err != nil {
				return err
			}
		}
		m := tx.Bucket(meta)
		if old := m.Get([]byte("identity")); old != nil && string(old) != identity {
			return errors.New("this directory belongs to a different node or cluster configuration")
		}
		return m.Put([]byte("identity"), []byte(identity))
	})
	if err != nil {
		db.Close()
		return nil, err
	}
	return &catalog{db}, nil
}

func number(b []byte) uint64 {
	if b == nil {
		return 0
	}
	return binary.BigEndian.Uint64(b)
}

func encoded(n uint64) []byte { return binary.BigEndian.AppendUint64(nil, n) }

func putJSON(b *bolt.Bucket, k string, value any) error {
	raw, err := json.Marshal(value)
	if err != nil {
		return err
	}
	return b.Put([]byte(k), raw)
}

func readRecord(tx *bolt.Tx, key string) (r record, err error) {
	if b := tx.Bucket(records).Get([]byte(key)); b != nil {
		err = json.Unmarshal(b, &r)
	}
	return
}

func reachable(r record) map[string]bool {
	out := map[string]bool{}
	for _, h := range r.Value.Blocks {
		out[h] = true
	}
	if r.Pending != nil {
		for _, h := range r.Pending.Value.Blocks {
			out[h] = true
		}
	}
	return out
}

func updateRefs(tx *bolt.Tx, before, after map[string]bool) error {
	b := tx.Bucket(refs)
	for h := range after {
		if !before[h] {
			key := []byte(h)
			if err := b.Put(key, encoded(number(b.Get(key))+1)); err != nil {
				return err
			}
		}
	}
	for h := range before {
		if after[h] {
			continue
		}
		key := []byte(h)
		count := number(b.Get(key))
		if count == 0 {
			return errors.New("inconsistent block reference count")
		}
		if count > 1 {
			if err := b.Put(key, encoded(count-1)); err != nil {
				return err
			}
		} else {
			if err := b.Delete(key); err != nil {
				return err
			}
			if err := tx.Bucket(blobs).Delete(key); err != nil {
				return err
			}
		}
	}
	return nil
}

// A retry must find its receipt before testing the (now possibly obsolete)
// base revision. Used both when resolving a delta and when applying its CAS.
func prepareResult(tx *bolt.Tx, c command, r record) (outcome, error) {
	if raw := tx.Bucket(receipts).Get([]byte(c.Key + "\x00" + c.Request)); raw != nil {
		var old receipt
		if err := json.Unmarshal(raw, &old); err != nil {
			return outcome{}, err
		}
		status := http.StatusOK
		if old.Signature != c.Signature {
			status = http.StatusConflict
		}
		return outcome{Status: status, Version: old.Version}, nil
	}
	if r.Version != c.Expected {
		return outcome{Status: http.StatusPreconditionFailed, Version: r.Version}, nil
	}
	if !c.Exists && !r.Exists {
		return outcome{Status: http.StatusNotFound, Version: r.Version}, nil
	}
	return outcome{}, nil
}

func (s *catalog) patchBase(c command) (base manifest, result outcome, err error) {
	err = s.db.View(func(tx *bolt.Tx) error {
		r, err := readRecord(tx, c.Key)
		if err != nil {
			return err
		}
		base = r.Value
		result, err = prepareResult(tx, c, r)
		if result.Status == 0 && !r.Exists {
			result = outcome{Status: http.StatusNotFound, Version: r.Version}
		}
		return err
	})
	return
}

func applyCommand(tx *bolt.Tx, c command, index uint64) (outcome, error) {
	r, err := readRecord(tx, c.Key)
	if err != nil {
		return outcome{}, err
	}
	result := outcome{Status: http.StatusOK, Version: r.Version}
	before := reachable(r)
	switch c.Action {
	case "prepare":
		if prior, err := prepareResult(tx, c, r); err != nil || prior.Status != 0 {
			return prior, err
		}
		r.Pending = &intent{index, c.Request, c.Signature, c.Exists, c.Value}
		if err := tx.Bucket(tickets).Put([]byte(c.Key), encoded(index)); err != nil {
			return outcome{}, err
		}
		result.Ticket = index
	case "publish", "abort":
		if r.Pending == nil || r.Pending.Ticket != c.Ticket {
			result.Status = http.StatusConflict
			return result, nil
		}
		if c.Action == "publish" {
			p := r.Pending
			r.Version, r.Exists, r.Value = index, p.Exists, p.Value
			result.Version = index
			if err := putJSON(tx.Bucket(receipts), c.Key+"\x00"+p.Request, receipt{p.Signature, index}); err != nil {
				return outcome{}, err
			}
		}
		r.Pending = nil
		if err := tx.Bucket(tickets).Delete([]byte(c.Key)); err != nil {
			return outcome{}, err
		}
	default:
		return outcome{}, errors.New("unsupported committed command")
	}
	if err := updateRefs(tx, before, reachable(r)); err != nil {
		return outcome{}, err
	}
	return result, putJSON(tx.Bucket(records), c.Key, r)
}

func (s *catalog) Apply(entry *raft.Log) interface{} {
	var c command
	var result outcome
	err := json.Unmarshal(entry.Data, &c)
	if err == nil {
		err = s.db.Update(func(tx *bolt.Tx) error {
			m := tx.Bucket(meta)
			// A crash after the Bolt commit but before Raft took its next
			// snapshot must not replay GC against newer, already stored blocks.
			if entry.Index <= number(m.Get(applied)) {
				return nil
			}
			var err error
			if result, err = applyCommand(tx, c, entry.Index); err != nil {
				return err
			}
			return m.Put(applied, encoded(entry.Index))
		})
	}
	if err != nil {
		log.Fatalf("cannot apply committed entry %d: %v", entry.Index, err)
	}
	return result
}

func (s *catalog) get(key string) (r record, err error) {
	err = s.db.View(func(tx *bolt.Tx) error {
		var e error
		r, e = readRecord(tx, key)
		return e
	})
	return
}

func (s *catalog) putBlock(key, hash string, ticket uint64, data []byte) (int, error) {
	status := http.StatusOK
	err := s.db.Update(func(tx *bolt.Tx) error {
		if number(tx.Bucket(meta).Get(applied)) < ticket {
			status = http.StatusTooEarly
			return nil
		}
		if ticket == 0 || number(tx.Bucket(tickets).Get([]byte(key))) != ticket {
			status = http.StatusConflict
			return nil
		}
		// A live/reserved hash may be shared by several values. Looking up
		// its reference count avoids decoding an entire manifest per block.
		h := []byte(hash)
		if tx.Bucket(refs).Get(h) == nil {
			status = http.StatusBadRequest
			return nil
		}
		b := tx.Bucket(blobs)
		if old := b.Get(h); old != nil && digest(old) == hash {
			return nil
		}
		return b.Put(h, data)
	})
	return status, err
}

func (s *catalog) block(hash string) (data []byte, err error) {
	err = s.db.View(func(tx *bolt.Tx) error {
		data = append(data, tx.Bucket(blobs).Get([]byte(hash))...)
		return nil
	})
	return
}

// Consensus snapshots contain the replicated directory and retry receipts.
// Block payloads live on DHT owners and must never be replaced by another
// voter's local subset when a lagging member installs a snapshot.
type checkpoint struct {
	Index    uint64
	Records  map[string]json.RawMessage
	Receipts map[string]json.RawMessage
}

func (s *catalog) Snapshot() (raft.FSMSnapshot, error) {
	p := checkpoint{Records: map[string]json.RawMessage{}, Receipts: map[string]json.RawMessage{}}
	err := s.db.View(func(tx *bolt.Tx) error {
		p.Index = number(tx.Bucket(meta).Get(applied))
		copyBucket := func(name []byte, target map[string]json.RawMessage) error {
			return tx.Bucket(name).ForEach(func(k, v []byte) error {
				target[string(k)] = append(json.RawMessage(nil), v...)
				return nil
			})
		}
		if err := copyBucket(records, p.Records); err != nil {
			return err
		}
		return copyBucket(receipts, p.Receipts)
	})
	return &p, err
}

func (p *checkpoint) Persist(sink raft.SnapshotSink) error {
	if err := json.NewEncoder(sink).Encode(p); err != nil {
		sink.Cancel()
		return err
	}
	return sink.Close()
}

func (*checkpoint) Release() {}

func (s *catalog) Restore(reader io.ReadCloser) error {
	defer reader.Close()
	var p checkpoint
	if err := json.NewDecoder(reader).Decode(&p); err != nil {
		return err
	}
	return s.db.Update(func(tx *bolt.Tx) error {
		if p.Index <= number(tx.Bucket(meta).Get(applied)) {
			return nil
		}
		for _, name := range [][]byte{records, receipts, refs, tickets} {
			if err := tx.DeleteBucket(name); err != nil {
				return err
			}
			if _, err := tx.CreateBucket(name); err != nil {
				return err
			}
		}
		for key, data := range p.Records {
			var r record
			if err := json.Unmarshal(data, &r); err != nil {
				return err
			}
			if err := updateRefs(tx, nil, reachable(r)); err != nil {
				return err
			}
			if r.Pending != nil {
				if err := tx.Bucket(tickets).Put([]byte(key), encoded(r.Pending.Ticket)); err != nil {
					return err
				}
			}
			if err := tx.Bucket(records).Put([]byte(key), data); err != nil {
				return err
			}
		}
		for id, data := range p.Receipts {
			if err := tx.Bucket(receipts).Put([]byte(id), data); err != nil {
				return err
			}
		}
		c := tx.Bucket(blobs).Cursor()
		// Collect keys first: deleting through a Bolt cursor can skip the next key.
		var obsolete [][]byte
		for k, _ := c.First(); k != nil; k, _ = c.Next() {
			if tx.Bucket(refs).Get(k) == nil {
				obsolete = append(obsolete, append([]byte(nil), k...))
			}
		}
		for _, k := range obsolete {
			if err := tx.Bucket(blobs).Delete(k); err != nil {
				return err
			}
		}
		return tx.Bucket(meta).Put(applied, encoded(p.Index))
	})
}
