//===- Goc/Cxx.h - C++ (and linkage) lowering ahead of goc's passes --===//
#ifndef GOC_CXX_H
#define GOC_CXX_H

namespace llvm {
class Module;
}

namespace goc {

// The goc-cxx pass (lib/Transforms/Cxx/GocCxx.cpp). Returns the number of
// errors it printed.
int runCxxLowering(llvm::Module &M);

} // namespace goc

#endif
