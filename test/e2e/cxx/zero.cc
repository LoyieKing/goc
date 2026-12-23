// A file with nothing but a zero-initialized variable: its object ends with
// an empty relocation table, which the Go linker must still be able to index.
long zeroOnly[4];
