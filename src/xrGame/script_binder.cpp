////////////////////////////////////////////////////////////////////////////
//	Module 		: script_binder.cpp
//	Created 	: 26.03.2004
//  Modified 	: 26.03.2004
//	Author		: Dmitriy Iassenev
//	Description : Script objects binder
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "pch_script.h"
#include "ai_space.h"
#include "../xrScripts/script_engine.h"
#include "script_binder.h"
#include "xrServer_Objects_ALife.h"
#include "script_binder_object.h"
#include "script_game_object.h"
#include "GameObject.h"
#include "Level.h"
#include <typeinfo>

CScriptBinder::CScriptBinder		()
{
	init					();
}

CScriptBinder::~CScriptBinder		()
{
	VERIFY					(!m_object);
}

void CScriptBinder::init			()
{
	m_object				= 0;
}

void CScriptBinder::clear			()
{
	try {
		xr_delete			(m_object);
	}
	catch(...) {
		m_object			= 0;
	}
	init					();
}

void CScriptBinder::reinit			()
{
	if (m_object) {
		try {
			m_object->reinit	();
		}
		catch(...) {
			clear			();
		}
	}
}

void CScriptBinder::Load			(const char* section)
{
}

void CScriptBinder::reload(const char* section)
{
	PROF_EVENT("CScriptBinder::reload");

	VERIFY(!m_object);
	if (!pSettings->line_exist(section, "script_binding"))
		return;

	luabind::functor<void>	lua_function;
	if (!ai().script_engine().functor(pSettings->r_string(section, "script_binding"), lua_function))
	{
		ai().script_engine().script_log(ScriptStorage::eLuaMessageTypeError, "function %s is not loaded!", pSettings->r_string(section, "script_binding"));
		return;
	}

	CGameObject* game_object = smart_cast<CGameObject*>(this);

	try
	{
		lua_function(game_object ? game_object->lua_game_object() : 0);
	}
	catch (...)
	{
		clear();
		return;
	}

	if (m_object)
	{
		try
		{
			m_object->reload(section);
		}
		catch (...)
		{
			clear();
		}
	}
}

bool CScriptBinder::net_Spawn(CSE_Abstract* DC)
{
	PROF_EVENT("CScriptBinder::net_Spawn");
	CSE_Abstract* abstract = (CSE_Abstract*)DC;
	CSE_ALifeObject* object = smart_cast<CSE_ALifeObject*>(abstract);

	if (object && m_object)
	{
		try
		{
			return m_object->net_Spawn(object);
		}
		catch (...)
		{
			clear();
		}
	}

	return true;
}

void CScriptBinder::net_Destroy()
{
	PROF_EVENT("CScriptBinder::net_Destroy");
	if (m_object)
	{
		try
		{
			m_object->net_Destroy();
		}
		catch(...)
		{
			clear();
		}
	}

	xr_delete(m_object);
}

void CScriptBinder::set_object(CScriptBinderObject* object)
{
	if (IsGameTypeSingleCompatible())
	{
		VERIFY2(!m_object, "Cannot bind to the object twice!");
		m_object = object;
	}
	else
	{
		xr_delete(object);
	}
}

// [GW compat] runs the binder update under SEH to record what a native fault inside a script call was
static DWORD g_gw_seh_code = 0;
static void* g_gw_seh_addr = nullptr;
static void* g_gw_seh_frames[48];
static USHORT g_gw_seh_nframes = 0;
static int GWSehFilter(EXCEPTION_POINTERS* ep)
{
	g_gw_seh_nframes = RtlCaptureStackBackTrace(0, 48, g_gw_seh_frames, nullptr);
	g_gw_seh_code = ep->ExceptionRecord->ExceptionCode;
	g_gw_seh_addr = ep->ExceptionRecord->ExceptionAddress;
	return EXCEPTION_CONTINUE_SEARCH; // only record; the C++ handlers below still run
}
static void GWBinderUpdate(CScriptBinderObject* obj, u32 dt)
{
	__try { obj->shedule_Update(dt); }
	__except (GWSehFilter(GetExceptionInformation())) {}
}

void CScriptBinder::shedule_Update(u32 time_delta)
{
	PROF_EVENT("CScriptBinder::shedule_Update");
	if (m_object)
	{
		try {
			g_gw_seh_code = 0;
			GWBinderUpdate(m_object, time_delta);
		}
		catch (const char* e) {
			// luabind error callback (CScriptEngine::lua_error) throws the Lua error text
			lua_State* L = g_pScriptEngine->lua();
			Msg("! [GW compat] script binder update of [%s]: lua error: %s | stack top type %s", m_object->m_object ? m_object->m_object->Name() : "?",
				e ? e : "(null)", L && lua_gettop(L) > 0 ? lua_typename(L, lua_type(L, -1)) : "-");
			g_pScriptEngine->print_stack();
			clear();
		}
		catch (std::exception& e) {
			Msg("! [GW compat] script binder update of [%s]: C++ exception %s: %s", m_object->m_object ? m_object->m_object->Name() : "?", typeid(e).name(), e.what());
			g_pScriptEngine->print_stack();
			clear();
		}
		catch (...) {
			// [GW compat] a Lua error here drops the binder for the rest of the session; say so in the log
			// (gw_ixray_compat wraps the actor binder update in pcall, so this should not happen for the actor)
			HMODULE mod = nullptr;
			char mod_name[MAX_PATH] = "?";
			if (g_gw_seh_addr && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)g_gw_seh_addr, &mod))
				GetModuleFileNameA(mod, mod_name, MAX_PATH);
			Msg("! [GW compat] script binder update of [%s] failed (SEH 0x%08x at %s+0x%llx), its script binder is removed",
				m_object->m_object ? m_object->m_object->Name() : "?", g_gw_seh_code, mod_name,
				(unsigned long long)((char*)g_gw_seh_addr - (char*)mod));
			for (USHORT i = 0; i < g_gw_seh_nframes; ++i)
			{
				HMODULE fm = nullptr;
				char fn[MAX_PATH] = "?";
				if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)g_gw_seh_frames[i], &fm))
					GetModuleFileNameA(fm, fn, MAX_PATH);
				Msg("!   frame %u: %s+0x%llx", i, strrchr(fn, '\\') ? strrchr(fn, '\\') + 1 : fn, (unsigned long long)((char*)g_gw_seh_frames[i] - (char*)fm));
			}
			g_pScriptEngine->print_stack();
			clear();
		}
		
	}
}

void CScriptBinder::save			(NET_Packet &output_packet)
{
	PROF_EVENT("CScriptBinder::save")
	if (m_object) {
		try {
			m_object->save	(&output_packet);
		}
		catch(...) {
			clear			();
		}
	}
}

void CScriptBinder::load			(IReader &input_packet)
{
	PROF_EVENT("CScriptBinder::load")
	if (m_object) {
		try {
			m_object->load	(&input_packet);
		}
		catch(...) {
			clear			();
		}
	}
}

bool CScriptBinder::net_SaveRelevant()
{
	if (m_object) {
		try {
			return			(m_object->net_SaveRelevant());
		}
		catch(...) {
			clear			();
		}
	}
	return							(false);
}

void CScriptBinder::net_Relcase		(CObject *object)
{
	PROF_EVENT("CScriptBinder::net_Relcase")
	CGameObject						*game_object = object->cast_game_object();
	if (m_object && game_object) {
		try {
			m_object->net_Relcase	(game_object->lua_game_object());
		}
		catch(...) {
			clear			();
		}
	}
}
