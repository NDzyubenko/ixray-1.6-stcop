#include "StdAfx.h"

#include "pch_script.h"
#include "UIRankingsCoC.h"
#include "../../xrUI/Widgets/UIScrollView.h"
#include "../../xrUI/UIXmlInit.h"
#include "../../xrUI/UIHelper.h"
#include "../../xrUI/Widgets/UIHint.h"
#include "../../xrUI/Widgets/UIStatic.h"
#include "../../xrUI/UICursor.h"
#include "../ai_space.h"
#include "../../xrScripts/script_engine.h"
#include "../string_table.h"

using namespace luabind;

CUIRankingsCoC::CUIRankingsCoC(CUIScrollView* parent):m_parent(parent)
{
}

CUIRankingsCoC::~CUIRankingsCoC()
{
	xr_delete(m_hint);
}

void CUIRankingsCoC::init_from_xml(CUIXml& xml, u8 index, bool bUnique)
{
	string128 tmp;
	xr_sprintf(tmp, sizeof(tmp), "%s", bUnique ? "coc_ranking_itm_actor" : "coc_ranking_itm");

	CUIXmlInit::InitWindow(xml, tmp, 0, this);

	XML_NODE* stored_root = xml.GetLocalRoot();
	XML_NODE* node = xml.NavigateToNode(tmp, 0);

	xml.SetLocalRoot(node);

	m_index		= index;
	m_name		= UIHelper::CreateStatic	(xml, "name", this);
	m_descr		= UIHelper::CreateStatic	(xml, "descr", this);
	m_icon		= UIHelper::CreateStatic	(xml, "icon", this);
	m_hint		= UIHelper::CreateHint		(xml, "hint_wnd");
	//m_border	= UIHelper::CreateStatic(xml, "border", this);

	xml.SetLocalRoot(stored_root);
	Show(false);
}
void CUIRankingsCoC::Update()
{
	// [GW compat] the row used to stop updating once shown: a stalker who died (or a list re-sorted on the
	// next PDA open) kept his old name and rank. Re-read the row twice a second instead.
	// Called both by the ranking window and, once the row is in the list, by the list's own child loop:
	// adding or removing it there would break that loop, so only the owner's call refreshes a listed row.
	if (ParentHasMe() && !m_owner_update)
		return;
	if (Device.dwTimeGlobal < m_next_refresh)
		return;
	m_next_refresh = Device.dwTimeGlobal + 500;

	luabind::functor<bool> functorCanShow;
	if (ai().script_engine().functor("pda.coc_rankings_can_show", functorCanShow))
	{
		if (functorCanShow(m_index))
		{
			{
				luabind::functor<const char*> functorSetName;
				if (ai().script_engine().functor("pda.coc_rankings_set_name", functorSetName))
					SetName(functorSetName(m_index));
				 
				luabind::functor<const char*> functorSetDescription;
				if (ai().script_engine().functor("pda.coc_rankings_set_description", functorSetDescription))
					SetDescription(functorSetDescription(m_index));
				 
				
				luabind::functor<const char*> functorSetHint;
				if (ai().script_engine().functor("pda.coc_rankings_set_hint", functorSetHint))
					SetHint(functorSetHint(m_index));
				 
				
				luabind::functor<const char*> functorSetIcon;
				if (ai().script_engine().functor("pda.coc_rankings_set_icon", functorSetIcon))
					SetIcon(functorSetIcon(m_index));

				/*
				luabind::functor<const char*> functorShowBorder;
				if (ai().script_engine().functor("pda.coc_rankings_show_border", functorShowBorder))
				{
					if (functorShowBorder(m_index))
					{
						if (!m_border->IsShown())
							m_border->Show(true);
					}
					else
					{
						if (m_border->IsShown())
							m_border->Show(false);
					}
				}
				*/

				if (!ParentHasMe())
					m_parent->AddWindow(this, false);
				if (!this->IsShown())
					Show(true);
			}
		} 
		else
		{
			if(ParentHasMe())
			{
				m_parent->RemoveWindow(this);
				if (IsShown())
					Show(false);
			}
		}
	}
}
bool CUIRankingsCoC::ParentHasMe()
{
	xrCriticalSectionGuard guard(m_parent->csUi);

	WINDOW_LIST::const_iterator it = std::find(m_parent->Items().begin(), m_parent->Items().end(), this);
	return it != m_parent->Items().end();
}
void CUIRankingsCoC::SetName(const char* name)
{
	m_name->TextItemControl()->SetColoringMode(true);
	m_name->TextItemControl()->SetUseNewLineMode(true);
	m_name->SetText(name);
}

void CUIRankingsCoC::SetDescription(const char* desc)
{
	m_descr->TextItemControl()->SetColoringMode(true);
	m_descr->TextItemControl()->SetUseNewLineMode(true);
	m_descr->SetText(desc);
	m_descr->AdjustHeightToText();
	Fvector2 descr_size = m_descr->GetWndSize();
	descr_size.y += 30.0f;
	if(descr_size.y>GetWndSize().y)
		SetWndSize(Fvector2().set(GetWndSize().x, descr_size.y));
}

void CUIRankingsCoC::SetHint(const char* hint)
{
	m_hint->set_text(g_pStringTable->translate(hint).c_str());
}

void CUIRankingsCoC::SetIcon(const char* icon)
{
	if (!xr_strcmp(icon, ""))
		return;

	m_icon->InitTexture(icon);
}

void CUIRankingsCoC::DrawHint()
{
	Frect r;
	GetAbsoluteRect(r);
	Fvector2 pos = UI().GetUICursor().GetCursorPosition();
	if(r.in(pos))
		m_hint->Draw();
}

void CUIRankingsCoC::Reset()
{
	if(ParentHasMe())
	{
		m_parent->RemoveWindow(this);
		Show(false);
	}
	inherited::Reset();
}