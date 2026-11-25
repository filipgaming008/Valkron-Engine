/* lua.hpp shim: makes sol2's `#include <lua.hpp>` resolve against the
   vendored Lua sources instead of any system Lua installation. Matches the
   canonical Lua-shipped lua.hpp: the C API must carry C linkage (extern
   "C") or C++ TUs emit mangled symbols that never resolve against
   libvlk_lua. */

#ifndef lua_hpp
#define lua_hpp

extern "C" {
#include "lua.h"
#include "lualib.h"
#include "lauxlib.h"
}

#endif /* lua_hpp */
