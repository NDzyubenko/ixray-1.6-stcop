////////////////////////////////////////////////////////////////////////////
//	Module 		: UIScriptSectionList.h
//	Description : [GW compat] Script drag-drop list of item *sections*
//	              (OpenXRay-CoC style xml:InitDragDropListEx used by
//	              Global War's new-game loadout screen and faction editor).
//
//	An item is identified by a key string. The key is either a plain
//	section ("wpn_ak74") or a weapon with attachments ("wpn_ak74|scope|gl");
//	the icon is taken from the first part.
////////////////////////////////////////////////////////////////////////////
#pragma once

#include "UIDragDropListEx.h"
#include "UICellItem.h"

class CUISectionCellItem final : public CUICellItem
{
	using inherited = CUICellItem;

public:
	explicit CUISectionCellItem(const shared_str& Key);

	const shared_str& Section() const { return m_key; }
	const char* SectionScript() const { return m_key.c_str(); }
	bool EqualTo(CUICellItem* itm) override;

	// a section has no condition: never show the bar the base class creates
	void Update() override;

	// free per-item value scripts attach (faction editor: spawn probability)
	float prop = 1.f;

private:
	shared_str m_key;
};

class CUIScriptSectionList final : public CUIDragDropListEx
{
	using inherited = CUIDragDropListEx;

public:
	CUIScriptSectionList();
	~CUIScriptSectionList() override;

	void AddSection(const char* Key);
	void AddSections(const luabind::object& Table);
	void AddWeaponAttachments(const char* WeaponSection);
	void RemoveSection(const char* Key);
	void ClearList();
	u32 SectionCount();
	luabind::object GetSections();
	luabind::object GetSectionsFiltered(bool OnlySelected);
	luabind::object GetSelectedSection();
	luabind::object GetSectionByIndex(u32 Index);
	CUISectionCellItem* GetCellBySection(const char* Key);

	void SelectOne(const char* Key);
	void SelectMultiple(const char* Key);
	void ResetAllSelected();

	void SetDraggingEnabled(bool Enabled) { m_dragging_enabled = Enabled; }

	void Update() override;

	void AddItemSelectedCallback(const luabind::object& Func, const luabind::object& Self);
	void AddItemDbClickCallback(const luabind::object& Func, const luabind::object& Self);

private:
	CUISectionCellItem* FindCell(const char* Key);
	void FireCallback(const luabind::object& Func, const luabind::object& Self, CUICellItem* Cell);

	bool OnStartDrag(CUICellItem* Cell);
	bool OnSelected(CUICellItem* Cell);
	bool OnDbClick(CUICellItem* Cell);

	bool m_dragging_enabled = true;
	// cells removed from inside their own click handler are freed next frame
	xr_vector<CUICellItem*> m_pending_delete;
	luabind::object m_selected_func, m_selected_self;
	luabind::object m_dbclick_func, m_dbclick_self;
};
