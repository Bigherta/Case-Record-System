// Build in PPCA/Raft/src so verification uses the user's actual 6.5840 checker.
package main

import (
	"encoding/json"
	"fmt"
	"os"
	"time"

	"6.5840/porcupine"
)

type operation struct {
	Client, Code   int
	Start, End     int64
	Method, Value  string
	Expected, Seen uint64
}

type state struct {
	version uint64
	value   string
}

func main() {
	var ops []operation
	if err := json.NewDecoder(os.Stdin).Decode(&ops); err != nil || len(ops) == 0 {
		fmt.Fprintln(os.Stderr, "invalid operation history", err)
		os.Exit(1)
	}
	var history []porcupine.Operation
	for _, op := range ops {
		history = append(history, porcupine.Operation{ClientId: op.Client, Input: op, Call: op.Start, Return: op.End})
	}
	model := porcupine.Model{
		Init: func() interface{} { return state{} },
		Step: func(previous, input, _ interface{}) (bool, interface{}) {
			current := previous.(state)
			op := input.(operation)
			if op.Method == "GET" {
				code := 200
				if current.version == 0 {
					code = 404
				}
				return op.Code == code && op.Seen == current.version && op.Value == current.value, current
			}
			if op.Expected != current.version {
				return op.Code == 412 && op.Seen == current.version, current
			}
			return op.Code == 200 && op.Seen > current.version, state{op.Seen, op.Value}
		},
	}
	result := porcupine.CheckOperationsTimeout(model, history, 8*time.Second)
	fmt.Printf("PPCA/Raft porcupine: %d concurrent GET/CAS operations: %s\n", len(ops), result)
	if result != porcupine.Ok {
		os.Exit(1)
	}
}
