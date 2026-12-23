"""Arguments of clang for C++ against the libcxx port."""
import os

import gocbuild

LIBC = os.path.join(gocbuild.BUILD, "libc", "include")
LIBCXX = os.path.join(gocbuild.BUILD, "libcxx", "include")


def args(std="c++20"):
    return ["-std=" + std, "-nostdinc", "-nostdinc++", "-isystem", LIBCXX, "-isystem", gocbuild.RESOURCE, "-isystem", LIBC]
