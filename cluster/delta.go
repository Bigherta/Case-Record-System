package main

import "encoding/binary"

const deltaType = "application/vnd.archivedb.block-delta.v1"
const maxDelta = 4 + maxValue + 4*((maxValue+blockSize-1)/blockSize)

type replacement struct {
	index int
	data  []byte
	hash  string
}

type blockWrite struct {
	size   int
	blocks []replacement
}

// Hash supplied payloads before entering the leader's write critical section.
func (w *blockWrite) add(index int, data []byte) {
	w.blocks = append(w.blocks, replacement{index, data, digest(data)})
}

func fullWrite(data []byte) blockWrite {
	w := blockWrite{size: len(data)}
	for start := 0; start < len(data); start += blockSize {
		w.add(start/blockSize, data[start:min(start+blockSize, len(data))])
	}
	return w
}

// Big-endian uint32 final size, followed by strictly increasing uint32 block
// indices and their bytes. Only the final block can be shorter than 4 KiB.
func decodeDelta(data []byte) (blockWrite, int) {
	if len(data) < 4 {
		return blockWrite{}, 400
	}
	size := binary.BigEndian.Uint32(data)
	if size > maxValue {
		return blockWrite{}, 413
	}
	w := blockWrite{size: int(size)}
	count := uint32((w.size + blockSize - 1) / blockSize)
	data = data[4:]
	previous := -1
	for len(data) > 0 {
		if len(data) < 4 {
			return blockWrite{}, 400
		}
		index := binary.BigEndian.Uint32(data)
		if index >= count || int(index) <= previous {
			return blockWrite{}, 400
		}
		length := min(blockSize, w.size-int(index)*blockSize)
		if len(data)-4 < length {
			return blockWrite{}, 400
		}
		w.add(int(index), data[4:4+length])
		data = data[4+length:]
		previous = int(index)
	}
	return w, 0
}

// Resolve against the immutable manifest at If-Match, without fetching or
// rehashing any old payload. An omitted block must exist at the same length.
func (w blockWrite) manifest(base manifest) (manifest, bool) {
	m := manifest{Size: w.size, Blocks: make([]string, (w.size+blockSize-1)/blockSize)}
	next := 0
	for i := range m.Blocks {
		if next < len(w.blocks) && w.blocks[next].index == i {
			m.Blocks[i] = w.blocks[next].hash
			next++
			continue
		}
		start := i * blockSize
		if i >= len(base.Blocks) || min(blockSize, base.Size-start) != min(blockSize, w.size-start) {
			return manifest{}, false
		}
		m.Blocks[i] = base.Blocks[i]
	}
	return m, true
}
