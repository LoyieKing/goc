// Package lib shares a header with package main, and has weak definitions.
package lib

func lib_odr(v int64) int64
func lib_address() uintptr
func lib_vtable() uintptr
func lib_add() int64
func lib_head() uintptr
func lib_name() int64
func lib_hook() int64
func lib_tunable() int64
func lib_both() uintptr
func lib_here() int64
func lib_absent() int64
func lib_present() int64
func lib_from_table(i int64) int64

func Odr(v int64) int64       { return lib_odr(v) }
func Address() uintptr        { return lib_address() }
func Vtable() uintptr         { return lib_vtable() }
func Add() int64              { return lib_add() }
func Head() uintptr           { return lib_head() }
func Name() int64             { return lib_name() }
func Hook() int64             { return lib_hook() }
func Tunable() int64          { return lib_tunable() }
func Both() uintptr           { return lib_both() }
func Here() int64             { return lib_here() }
func Absent() int64           { return lib_absent() }
func Present() int64          { return lib_present() }
func FromTable(i int64) int64 { return lib_from_table(i) }
