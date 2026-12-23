// Package lib allocates; a program that defines operator new changes what it
// gets.
package lib

func lib_new() *int64
func lib_delete(p *int64)
func lib_new_nothrow() *int64

func New() *int64        { return lib_new() }
func NewNothrow() *int64 { return lib_new_nothrow() }
func Delete(p *int64)    { lib_delete(p) }
