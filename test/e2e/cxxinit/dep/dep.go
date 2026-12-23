// Package dep is initialised before package main, its C++ too.
package dep

import "unsafe"

func dep_note(id int64)
func dep_log(n *int64) *int64
func dep_answer() int64

// Set from a C++ global: its constructor must have run.
var Answer = dep_answer()

func init() { Note(2) }

func Note(id int64) { dep_note(id) }

func Log() []int64 {
	var n int64
	p := dep_log(&n)
	return append([]int64(nil), unsafe.Slice(p, n)...)
}
