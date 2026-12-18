////////////////////////////////////////////////////////////////////////////
//	Module 		: UIScriptSectionList.cpp
//	Description : [GW compat] see header
////////////////////////////////////////////////////////////////////////////
#include "StdAfx.h"
#include "pch_script.h"
#include "UIScriptSectionList.h"
#include "UIInventoryUtilities.h"
#include "../../xrUI/Widgets/UIItemStateDisplay.h"
#include "../ai_space.h"
#include "../../xrScripts/script_engine.h"

namespace
{
	// "wpn_ak74|scope|gl" -> "wpn_ak74"
	shared_str IconSection(const shared_str& Key)
	{
		const char* Str = Key.c_str();
		if (!Str)
			return Key;

		const char* Sep = strchr(Str, '|');
		if (!Sep)
			return Key;

		xr_string Base(Str, Sep - Str);
		return shared_str(Base.c_str());
	}
}

// ---------------------------------------------------------------------------
CUISectionCellItem::CUISectionCellItem(const shared_str& Key)
	: inherited(nullptr), m_key(Key)
{
	const shared_str Icon = IconSection(m_key);
	const char* Sect = Icon.c_str();
	const float ScaleIcon = READ_IF_EXISTS(pSettings, r_float, Sect, "inv_scale", 1.0f);
	const char* IconsTexture = READ_IF_EXISTS(pSettings, r_string, Sect, "icons_texture", nullptr);

	const int GridX = READ_IF_EXISTS(pSettings, r_s32, Sect, "inv_grid_x", 0);
	const int GridY = READ_IF_EXISTS(pSettings, r_s32, Sect, "inv_grid_y", 0);
	const int GridW = READ_IF_EXISTS(pSettings, r_s32, Sect, "inv_grid_width", 1);
	const int GridH = READ_IF_EXISTS(pSettings, r_s32, Sect, "inv_grid_height", 1);

	m_grid_size.set(GridW, GridH);

	inherited::SetShader(InventoryUtilities::GetEquipmentIconsShader(IconsTexture));

	Frect Rect;
	Rect.lt.set(INV_GRID_WIDTH(ScaleIcon) * GridX, INV_GRID_HEIGHT(ScaleIcon) * GridY);
	Rect.rb.set(Rect.lt.x + INV_GRID_WIDTH(ScaleIcon) * GridW, Rect.lt.y + INV_GRID_HEIGHT(ScaleIcon) * GridH);
	inherited::SetTextureRect(Rect);
	inherited::SetStretchTexture(true);
}

void CUISectionCellItem::Update()
{
	inherited::Update();
	if (m_pConditionState)
		m_pConditionState->Show(false);
}

bool CUISectionCellItem::EqualTo(CUICellItem* itm)
{
	const CUISectionCellItem* Other = smart_cast<CUISectionCellItem*>(itm);
	return Other && Other->m_key == m_key;
}

// ---------------------------------------------------------------------------
CUIScriptSectionList::CUIScriptSectionList()
{
	m_f_item_start_drag = DRAG_CELL_EVENT(this, &CUIScriptSectionList::OnStartDrag);
	m_f_item_selected = DRAG_CELL_EVENT(this, &CUIScriptSectionList::OnSelected);
	m_f_item_db_click = DRAG_CELL_EVENT(this, &CUIScriptSectionList::OnDbClick);
}

CUIScriptSectionList::~CUIScriptSectionList()
{
	ClearList();
	for (CUICellItem* Cell : m_pending_delete)
		xr_delete(Cell);
	m_pending_delete.clear();
}

void CUIScriptSectionList::Update()
{
	for (CUICellItem* Cell : m_pending_delete)
		xr_delete(Cell);
	m_pending_delete.clear();

	inherited::Update();
}

void CUIScriptSectionList::AddSection(const char* Key)
{
	if (!Key || !*Key)
		return;

	const shared_str Icon = IconSection(Key);
	if (!pSettings->section_exist(Icon))
	{
		Msg("! [GW compat] CUIDragDropListEx::AddItem: unknown section [%s]", Key);
		return;
	}

	CUISectionCellItem* Cell = new CUISectionCellItem(Key);
	SetItem(Cell);
}

void CUIScriptSectionList::AddSections(const luabind::object& Table)
{
	if (!Table.is_valid() || Table.type() != LUA_TTABLE)
		return;

	for (luabind::object::iterator It = Table.begin(); It != Table.end(); ++It)
	{
		luabind::object Value = *It;
		if (Value.type() == LUA_TSTRING)
			AddSection(luabind::object_cast<const char*>(Value));
	}
}

void CUIScriptSectionList::AddWeaponAttachments(const char* WeaponSection)
{
	if (!WeaponSection || !pSettings->section_exist(WeaponSection))
		return;

	// status 2 = attachable addon
	auto Attachable = [WeaponSection](const char* StatusKey)
	{
		return READ_IF_EXISTS(pSettings, r_s32, WeaponSection, StatusKey, 0) == 2;
	};

	auto AddList = [this](const char* List)
	{
		if (!List || !*List)
			return;

		string256 Item;
		const int Count = _GetItemCount(List);
		for (int i = 0; i < Count; ++i)
		{
			_GetItem(List, i, Item);
			if (*Item && pSettings->section_exist(Item) && !FindCell(Item))
				AddSection(Item);
		}
	};

	if (Attachable("scope_status"))
	{
		// CoC/Anomaly style list, then classic single scope
		AddList(READ_IF_EXISTS(pSettings, r_string, WeaponSection, "scopes", nullptr));
		AddList(READ_IF_EXISTS(pSettings, r_string, WeaponSection, "scope_name", nullptr));
	}
	if (Attachable("silencer_status"))
		AddList(READ_IF_EXISTS(pSettings, r_string, WeaponSection, "silencer_name", nullptr));
	if (Attachable("grenade_launcher_status"))
		AddList(READ_IF_EXISTS(pSettings, r_string, WeaponSection, "grenade_launcher_name", nullptr));
}

CUISectionCellItem* CUIScriptSectionList::FindCell(const char* Key)
{
	if (!Key)
		return nullptr;

	const u32 Count = ItemsCount();
	for (u32 i = 0; i < Count; ++i)
	{
		CUISectionCellItem* Cell = smart_cast<CUISectionCellItem*>(GetItemIdx(i));
		if (Cell && xr_strcmp(Cell->Section(), Key) == 0)
			return Cell;
	}
	return nullptr;
}

CUISectionCellItem* CUIScriptSectionList::GetCellBySection(const char* Key)
{
	return FindCell(Key);
}

void CUIScriptSectionList::RemoveSection(const char* Key)
{
	CUISectionCellItem* Cell = FindCell(Key);
	if (!Cell)
		return;

	if (GetSelectedItem() == Cell)
		ClearSelectedItem();

	CUICellItem* Removed = RemoveItem(Cell, false);
	if (Removed)
	{
		Removed->Show(false);
		m_pending_delete.push_back(Removed);
	}
}

void CUIScriptSectionList::ClearList()
{
	ClearSelectedItem();
	ClearAll(true);
}

u32 CUIScriptSectionList::SectionCount()
{
	return ItemsCount();
}

luabind::object CUIScriptSectionList::GetSectionsFiltered(bool OnlySelected)
{
	luabind::object Result = luabind::newtable(ai().script_engine().lua());
	int Index = 1;

	const u32 Count = ItemsCount();
	for (u32 i = 0; i < Count; ++i)
	{
		CUISectionCellItem* Cell = smart_cast<CUISectionCellItem*>(GetItemIdx(i));
		if (!Cell || (OnlySelected && !Cell->m_cur_mark))
			continue;

		Result[Index++] = Cell->Section().c_str();
	}
	return Result;
}

luabind::object CUIScriptSectionList::GetSections()
{
	return GetSectionsFiltered(false);
}

luabind::object CUIScriptSectionList::GetSelectedSection()
{
	const u32 Count = ItemsCount();
	for (u32 i = 0; i < Count; ++i)
	{
		CUISectionCellItem* Cell = smart_cast<CUISectionCellItem*>(GetItemIdx(i));
		if (Cell && Cell->m_cur_mark)
			return luabind::object(ai().script_engine().lua(), Cell->Section().c_str());
	}
	return luabind::object();
}

luabind::object CUIScriptSectionList::GetSectionByIndex(u32 Index)
{
	if (Index < ItemsCount())
	{
		if (CUISectionCellItem* Cell = smart_cast<CUISectionCellItem*>(GetItemIdx(Index)))
			return luabind::object(ai().script_engine().lua(), Cell->Section().c_str());
	}
	return luabind::object();
}

void CUIScriptSectionList::SelectOne(const char* Key)
{
	ResetAllSelected();
	if (CUISectionCellItem* Cell = FindCell(Key))
		Cell->Mark(true);
}

void CUIScriptSectionList::SelectMultiple(const char* Key)
{
	if (CUISectionCellItem* Cell = FindCell(Key))
		Cell->Mark(!Cell->m_cur_mark);
}

void CUIScriptSectionList::ResetAllSelected()
{
	const u32 Count = ItemsCount();
	for (u32 i = 0; i < Count; ++i)
	{
		if (CUICellItem* Cell = GetItemIdx(i))
			Cell->Mark(false);
	}
}

void CUIScriptSectionList::AddItemSelectedCallback(const luabind::object& Func, const luabind::object& Self)
{
	m_selected_func = Func;
	m_selected_self = Self;
}

void CUIScriptSectionList::AddItemDbClickCallback(const luabind::object& Func, const luabind::object& Self)
{
	m_dbclick_func = Func;
	m_dbclick_self = Self;
}

void CUIScriptSectionList::FireCallback(const luabind::object& Func, const luabind::object& Self, CUICellItem* Cell)
{
	if (!Func.is_valid() || Func.type() != LUA_TFUNCTION)
		return;

	CUISectionCellItem* SectionCell = smart_cast<CUISectionCellItem*>(Cell);
	if (!SectionCell)
		return;

	// GW passes callbacks as (method, self): call method(self, key)
	luabind::call_function<void>(Func, Self, SectionCell->Section().c_str());
}

bool CUIScriptSectionList::OnStartDrag(CUICellItem*)
{
	// true = handled, the list won't create a drag item
	return !m_dragging_enabled;
}

bool CUIScriptSectionList::OnSelected(CUICellItem* Cell)
{
	FireCallback(m_selected_func, m_selected_self, Cell);
	return false;
}

bool CUIScriptSectionList::OnDbClick(CUICellItem* Cell)
{
	FireCallback(m_dbclick_func, m_dbclick_self, Cell);
	return true;
}
