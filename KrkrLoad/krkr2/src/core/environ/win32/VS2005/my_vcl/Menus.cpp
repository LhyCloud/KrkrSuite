#include "Menus.hpp"
#include <map>

static UINT g_nextMenuId = 0x6000;
static std::map<UINT, TMenuItem*> g_menuIdMap;

static std::wstring MenuTextToWide(const AnsiString& text)
{
	const char* p = text.c_str();
	if(!p || !*p) return std::wstring();
	int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, -1, NULL, 0);
	UINT cp = CP_UTF8;
	if(n <= 0)
	{
		n = MultiByteToWideChar(CP_ACP, 0, p, -1, NULL, 0);
		cp = CP_ACP;
	}
	if(n <= 0) return std::wstring();
	std::wstring w;
	w.resize(n);
	MultiByteToWideChar(cp, 0, p, -1, &w[0], n);
	if(!w.empty() && w.back() == L'\0') w.pop_back();
	return w;
}

//----------------------------------------------------------------------------
//----------------------------------------------------------------------------
// 個々のメニュー項目を操作するオブジェクト
//class TMenuItem : public TComponent
TMenuItem::TMenuItem(TComponent* owner) : TComponent(owner)
{
	m_AutoHotkeys = 0;
	m_Checked = false;
	m_Enabled = true;
	m_GroupIndex = 0;
	m_Handle = ::CreatePopupMenu();
	m_MenuIndex = 0;
	m_Parent = NULL;
	m_RadioItem = false;
	m_Visible = true;
	m_ShortCut = 0;
	m_Count = 0;
	m_MenuID = 0;
}
TMenuItem::~TMenuItem()
{
	UnregisterCommandIDs();
	m_Children.clear();
}

/*	PROPERTY(int, AutoHotkeys);
	PROPERTY(AnsiString, Caption );
	PROPERTY(bool, Checked);
	PROPERTY(int, Count);
	PROPERTY(bool,Enabled);
	PROPERTY(int, GroupIndex);
	PROPERTY(HMENU, Handle);
	PROPERTY(int, MenuIndex);
	PROPERTY(TMenuItem*, Parent);
	PROPERTY(bool, RadioItem);
	PROPERTY(TShortCut, ShortCut);
	PROPERTY(bool,Visible);
	TMenuItem* Items[10];
*/

	// メソッド
void TMenuItem::Add(TMenuItem* item)
{
	if(!item) return;
	item->m_Parent = this;
	m_Children.push_back(item);
	m_Count = (int)m_Children.size();
	RefreshUp();
}
void TMenuItem::Click()
{
	if(OnClick) OnClick(this);
}
void TMenuItem::Delete(int index)
{
	if(index < 0 || index >= (int)m_Children.size()) return;
	if(m_Children[index]) m_Children[index]->UnregisterCommandIDs();
	m_Children[index]->m_Parent = NULL;
	m_Children.erase(m_Children.begin() + index);
	m_Count = (int)m_Children.size();
	RefreshUp();
}
void TMenuItem::Insert(int index, TMenuItem* item)
{
	if(!item) return;
	if(index < 0) index = 0;
	if(index > (int)m_Children.size()) index = (int)m_Children.size();
	item->m_Parent = this;
	m_Children.insert(m_Children.begin() + index, item);
	m_Count = (int)m_Children.size();
	RefreshUp();
}
int  TMenuItem::IndexOf(TMenuItem* item)
{
	for(size_t i = 0; i < m_Children.size(); i++)
		if(m_Children[i] == item) return (int)i;
	return -1;
}

	// イベント。クロージャー
//	boost::function1<void, System::TObject*> OnClick;
//};

//----------------------------------------------------------------------------
//	PROPERTY_ARY(TMenuItem*, Items);
void TMenuItem::setItems(int index, TMenuItem * item)
{
	if(index < 0) return;
	if(index >= (int)m_Children.size())
	{
		if(index == (int)m_Children.size()) Add(item);
		return;
	}
	if(m_Children[index]) m_Children[index]->UnregisterCommandIDs();
	if(m_Children[index]) m_Children[index]->m_Parent = NULL;
	m_Children[index] = item;
	if(item) item->m_Parent = this;
	RefreshUp();
}

TMenuItem* TMenuItem::getItems(int index) const
{
	if(index >= 0 && index < (int)m_Children.size()) return m_Children[index];
	return NULL;
}

void TMenuItem::InitMainMenuRoot()
{
	if(m_Handle) ::DestroyMenu(m_Handle);
	m_Handle = ::CreateMenu();
}

void TMenuItem::RegisterCommandIDs()
{
	if(m_MenuID) g_menuIdMap[m_MenuID] = this;
	for(size_t i = 0; i < m_Children.size(); ++i)
		if(m_Children[i]) m_Children[i]->RegisterCommandIDs();
}

void TMenuItem::UnregisterCommandIDs()
{
	if(m_MenuID)
	{
		std::map<UINT, TMenuItem*>::iterator it = g_menuIdMap.find(m_MenuID);
		if(it != g_menuIdMap.end() && it->second == this) g_menuIdMap.erase(it);
	}
	for(size_t i = 0; i < m_Children.size(); ++i)
		if(m_Children[i]) m_Children[i]->UnregisterCommandIDs();
}

void TMenuItem::RebuildNativeMenu()
{
	if(!m_Handle) m_Handle = ::CreatePopupMenu();
	int oldcount = ::GetMenuItemCount(m_Handle);
	for(int i = oldcount - 1; i >= 0; --i)
		::RemoveMenu(m_Handle, (UINT)i, MF_BYPOSITION);
	int insertpos = 0;
	for(size_t i = 0; i < m_Children.size(); ++i)
	{
		TMenuItem* c = m_Children[i];
		if(!c) continue;
		if(!c->m_Handle) c->m_Handle = ::CreatePopupMenu();
		if(c->m_MenuID == 0) c->m_MenuID = ++g_nextMenuId;
		c->RegisterCommandIDs();
		if(!c->m_Visible)
		{
			c->m_MenuIndex = -1;
			continue;
		}
		std::wstring text = MenuTextToWide(c->m_Caption);
		MENUITEMINFOW mii;
		ZeroMemory(&mii, sizeof(mii));
		mii.cbSize = sizeof(mii);
		mii.fMask = MIIM_FTYPE | MIIM_STRING | MIIM_STATE | MIIM_ID;
		mii.fType = MFT_STRING;
		if(c->m_RadioItem) mii.fType |= MFT_RADIOCHECK;
		mii.fState = c->m_Enabled ? MFS_ENABLED : MFS_DISABLED;
		if(c->m_Checked) mii.fState |= MFS_CHECKED;
		mii.wID = c->m_MenuID;
		mii.dwTypeData = text.empty() ? NULL : &text[0];
		mii.cch = (UINT)text.size();
		if(!c->m_Children.empty())
		{
			mii.fMask |= MIIM_SUBMENU;
			mii.hSubMenu = c->m_Handle;
		}
		::InsertMenuItemW(m_Handle, (UINT)insertpos, TRUE, &mii);
		c->m_MenuIndex = insertpos++;
	}
}

void TMenuItem::UpdateNativeMenu()
{
	RefreshUp();
}

void TMenuItem::RefreshUp()
{
	RebuildNativeMenu();
	if(m_Parent) m_Parent->RefreshUp();
}

bool TVPDispatchMenuCommand(UINT MenuID)
{
	std::map<UINT, TMenuItem*>::iterator it = g_menuIdMap.find(MenuID);
	if(it == g_menuIdMap.end() || !it->second) return false;
	it->second->Click();
	return true;
}

//----------------------------------------------------------------------------
//----------------------------------------------------------------------------
//class TMenu : public TComponent
//{
//public:
TMenu::TMenu(TComponent* owner) : TComponent(owner)
{
	m_Items = new TMenuItem(owner);
	m_Visible = true;
}
TMenu::~TMenu()
{
	if(m_Items)
	{
		delete m_Items;
		m_Items = NULL;
	}
}
//	PROPERTY_ARY(TMenuItem*, Items);
//	PROPERTY(bool, Visible);

//----------------------------------------------------------------------------
//WM_KEY メッセージがメニューの項目に設定したショートカットキーを含むとき、メニュー項目の Click メソッドを実行する
bool __fastcall TMenu::IsShortCut(Messages::TWMKey &Message)
{
	return false;
}


//----------------------------------------------------------------------------
//----------------------------------------------------------------------------
TMainMenu::TMainMenu(TComponent* owner) : TMenu(owner)
{
	if(Items) Items->InitMainMenuRoot();
}

//----------------------------------------------------------------------------
//----------------------------------------------------------------------------
TPopupMenu::TPopupMenu(TComponent* owner) : TMenu(owner)
{
}

//----------------------------------------------------------------------------
//----------------------------------------------------------------------------
// 関数
//----------------------------------------------------------------------------
//Menus.hpp
//テキスト文字列から TShortCut 型を返す
TShortCut  TextToShortCut(const AnsiString&)
{
	return TShortCut(0);
}
//----------------------------------------------------------------------------
//Menus.hpp
//メニューショートカットを説明する文字列に変換する
AnsiString ShortCutToText(TShortCut)
{
	return AnsiString();
}

//----------------------------------------------------------------------------
//Menus.hpp
//メニューショートカットの仮想キーコードとシフト状態を返す
void ShortCutToKey( TShortCut ShortCut, Word & Key, TShiftState &Shift )
{
	Key = 0;
	Shift = TShiftState();
}
