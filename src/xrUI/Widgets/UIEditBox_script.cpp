#include "stdafx.h"
#include "UIEditBox.h"

#include <luabind/luabind.hpp>

using namespace luabind;

#pragma optimize("s",on)
void CUIEditBox::script_register(lua_State *L)
{
	module(L)
	[
		class_<CUICustomEdit, CUIWindow>("CUICustomEdit")
		.def("SetText",				&CUICustomEdit::SetText)
		.def("GetText",				&CUICustomEdit::GetText)
		.def("CaptureFocus",		&CUICustomEdit::CaptureFocus)
		.def("SetNextFocusCapturer",&CUICustomEdit::SetNextFocusCapturer)
		// [GW compat] OpenXRay multi-line edit API, single-line fallback
		.def("SetTextFromLtxLine",	+[](CUICustomEdit* self, const char* text) { self->SetText(text); })
		.def("GetTextAsLtxLine",	+[](CUICustomEdit* self) { return self->GetText(); }),		

		class_<CUIEditBox, CUICustomEdit>("CUIEditBox")
		.def(						constructor<>())
		.def("InitTexture",			&CUIEditBox::InitTexture)
        .def("InitTexture",			+[](CUIEditBox* self, const char* texture) { self->InitTexture(texture); })
	];
}