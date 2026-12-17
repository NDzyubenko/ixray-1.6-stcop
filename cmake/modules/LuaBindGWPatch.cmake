# [GW compat] Lua numbers passed to u32 parameters (colors from GetARGB(255, ...) are
# negative in Lua) went through static_cast<unsigned int>(double), which MSVC saturates
# to 0 for negative values: every scripted color with alpha 255 became black.
# Convert through a 64-bit integer instead so the bits wrap like the original engine.
set(_file "${SOURCE_DIR}/luabind/include/luabind/detail/policy.hpp")
file(READ "${_file}" _src)
string(REPLACE
    "return static_cast<unsigned int>(lua_tonumber(L, index));"
    "return static_cast<unsigned int>(static_cast<long long>(lua_tonumber(L, index)));"
    _src "${_src}")
file(WRITE "${_file}" "${_src}")
