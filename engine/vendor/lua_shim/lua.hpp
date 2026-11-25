/* lua.hpp shim: makes sol2's `#include <lua.hpp>` resolve against the
   vendored Lua sources instead of any system Lua installation. */

#ifndef lua_hpp
#define lua_hpp

#include "lua.h"
#include "lualib.h"
#include "lauxlib.h"

#endif /* lua_hpp */
