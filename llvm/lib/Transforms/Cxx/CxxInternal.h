//===- CxxInternal.h - shared by the parts of the goc-cxx pass -------===//
#ifndef GOC_CXX_INTERNAL_H
#define GOC_CXX_INTERNAL_H

#include "Goc/Cxx.h"
#include "llvm/ADT/StringRef.h"
#include <string>

namespace goc::cxx {

// Name with every character that is not one of an identifier replaced by _.
std::string identifier(llvm::StringRef Name);

void lowerThreadLocals(llvm::Module &M);

void lowerVarArgs(llvm::Module &M);

} // namespace goc::cxx

#endif
