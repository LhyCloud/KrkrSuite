#include "ComCtrls.hpp"
#include <string>
#include <richedit.h>

namespace
{
	std::wstring AcpToWide(const char* p)
	{
		if (!p || !*p) return std::wstring();
		int n = MultiByteToWideChar(CP_ACP, 0, p, -1, NULL, 0);
		if (n <= 0) return std::wstring();
		std::wstring w((size_t)n, L'\0');
		MultiByteToWideChar(CP_ACP, 0, p, -1, &w[0], n);
		w.resize((size_t)n - 1);
		return w;
	}

	AnsiString WideToAcp(const wchar_t* p, int len)
	{
		if (!p || len <= 0) return AnsiString();
		int n = WideCharToMultiByte(CP_ACP, 0, p, len, NULL, 0, NULL, NULL);
		if (n <= 0) return AnsiString();
		std::string s((size_t)n, '\0');
		WideCharToMultiByte(CP_ACP, 0, p, len, &s[0], n, NULL, NULL);
		return AnsiString(s.c_str());
	}

	COLORREF ResolveColor(TColor col)
	{
		if (col & 0x80000000u)
		{
			int idx = (int)(col & 0xFFu);
			if (idx >= 0 && idx <= 30) return GetSysColor(idx);
		}
		return (COLORREF)(col & 0xFFFFFFu);
	}

	void GetSelRange(HWND hwnd, bool rich, int& start, int& end)
	{
		start = end = 0;
		if (!hwnd) return;
		if (rich)
		{
			CHARRANGE cr;
			cr.cpMin = cr.cpMax = 0;
			SendMessageW(hwnd, EM_EXGETSEL, 0, (LPARAM)&cr);
			start = (int)cr.cpMin;
			end = (int)cr.cpMax;
		}
		else
		{
			DWORD s = 0, e = 0;
			SendMessageW(hwnd, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
			start = (int)s;
			end = (int)e;
		}
	}

	void SetSelRange(HWND hwnd, bool rich, int start, int end)
	{
		if (!hwnd) return;
		if (rich)
		{
			CHARRANGE cr;
			cr.cpMin = start;
			cr.cpMax = end;
			SendMessageW(hwnd, EM_EXSETSEL, 0, (LPARAM)&cr);
		}
		else
		{
			SendMessageW(hwnd, EM_SETSEL, (WPARAM)start, (LPARAM)end);
		}
	}
}

//----------------------------------------------------------------------------
class TRichEditLines : public TStrings
{
	TRichEdit* m_Owner;
	void Changed()
	{
		if (m_Owner && !m_Owner->m_Syncing) m_Owner->SyncFromLinesToEditor();
	}
	void SyncFromEditor() const
	{
		if (m_Owner) const_cast<TRichEdit*>(m_Owner)->SyncFromEditorToLines();
	}
public:
	TRichEditLines(TRichEdit* owner) : m_Owner(owner) {}

	virtual int getCount() const
	{
		SyncFromEditor();
		return TStrings::getCount();
	}
	virtual AnsiString getStrings(int Index) const
	{
		SyncFromEditor();
		return TStrings::getStrings(Index);
	}
	virtual AnsiString getText() const
	{
		SyncFromEditor();
		return TStrings::getText();
	}
	virtual void setText(AnsiString str)
	{
		TStrings::setText(str);
		Changed();
	}
	virtual int Add(const AnsiString& s)
	{
		int r = TStrings::Add(s);
		Changed();
		return r;
	}
	virtual void Assign(TObject* Source)
	{
		if (Source == this) return;
		TStrings::Assign(Source);
		Changed();
	}
	virtual void Delete(int Index)
	{
		if (Index < 0 || Index >= (int)m_Strings.size()) return;
		TStrings::Delete(Index);
		Changed();
	}
	virtual void Clear()
	{
		TStrings::Clear();
		Changed();
	}
	virtual void Move(int CurIndex, int NewIndex)
	{
		TStrings::Move(CurIndex, NewIndex);
		Changed();
	}
	virtual void SaveToFile(const AnsiString& FileName)
	{
		SyncFromEditor();
		TStrings::SaveToFile(FileName);
	}
	virtual void LoadFromFile(const AnsiString& FileName)
	{
		TStrings::LoadFromFile(FileName);
		Changed();
	}
};

//----------------------------------------------------------------------------
//----------------------------------------------------------------------------
TToolBar::TToolBar(TComponent* owner) : TToolWindow(owner)
{
	if (m_wxWindow)
	{
		m_wxWindow->SetSize(0, 0, 100, 24);
		m_wxWindow->Show(false);
	}
}

//----------------------------------------------------------------------------
//----------------------------------------------------------------------------
TRichEdit::TRichEdit( TComponent* owner ) : TCustomMemo(owner)
{
	m_Lines = NULL;
	m_Syncing = false;
	m_IsRichEdit = false;
	m_EditLeft = 0;
	m_EditTop = 0;
	m_EditWidth = 0;
	m_EditHeight = 0;
	m_EditVisible = true;
	m_ReadOnly = false;
	m_WordWrap = true;
	m_ScrollBars = ssVertical;
	m_Color = clWindow;
	m_Handle = 0;
	if (m_Font) m_Font->Color = clWindowText;
	m_Lines = new TRichEditLines(this);
	CreateEditor();
}

//----------------------------------------------------------------------------
TRichEdit::~TRichEdit()
{
	if (m_Handle && IsWindow(m_Handle))
	{
		DestroyWindow(m_Handle);
	}
	m_Handle = 0;
	delete m_Lines;
	m_Lines = NULL;
}

void TRichEdit::CreateEditor()
{
	if (m_Handle) return;
	TWinControl* parent = getParent();
	if (!parent) return;
	HWND parentHwnd = (HWND)parent->getHandle();
	if (!parentHwnd) return;

	DWORD style = WS_CHILD | WS_TABSTOP | ES_MULTILINE | ES_WANTRETURN | ES_NOHIDESEL;
	if (m_EditVisible) style |= WS_VISIBLE;
	if (m_WordWrap)
	{
		style |= ES_AUTOVSCROLL;
	}
	else
	{
		style |= ES_AUTOHSCROLL | ES_AUTOVSCROLL;
	}
	if (m_ScrollBars == ssVertical || m_ScrollBars == ssBoth) style |= WS_VSCROLL;
	if (m_ScrollBars == ssHorizontal || m_ScrollBars == ssBoth) style |= WS_HSCROLL;

	m_IsRichEdit = false;
	m_Handle = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
		style, m_EditLeft, m_EditTop, m_EditWidth > 0 ? m_EditWidth : 100,
		m_EditHeight > 0 ? m_EditHeight : 100, parentHwnd, NULL, NULL, NULL);
	if (!m_Handle) return;

	SendMessageW(m_Handle, WM_SETFONT,
		(WPARAM)(m_Font ? m_Font->Handle : (HFONT)GetStockObject(DEFAULT_GUI_FONT)), TRUE);
	SendMessageW(m_Handle, EM_SETREADONLY, m_ReadOnly ? TRUE : FALSE, 0);
	ApplyBackground();
	ApplyFontFormat();
	MoveWindow(m_Handle, m_EditLeft, m_EditTop,
		m_EditWidth > 0 ? m_EditWidth : 100,
		m_EditHeight > 0 ? m_EditHeight : 100, TRUE);
}

//----------------------------------------------------------------------------
void TRichEdit::ApplyBackground()
{
	if (!m_Handle || !m_IsRichEdit) return;
	SendMessageW(m_Handle, EM_SETBKGNDCOLOR, 0, (LPARAM)ResolveColor(m_Color));
}

//----------------------------------------------------------------------------
void TRichEdit::ApplyFontFormat()
{
	if (!m_Handle || !m_IsRichEdit) return;
	CHARFORMATW cf;
	memset(&cf, 0, sizeof(cf));
	cf.cbSize = sizeof(cf);
	cf.dwMask = CFM_FACE | CFM_SIZE | CFM_COLOR | CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_STRIKEOUT;
	std::wstring face = L"Microsoft Sans Serif";
	int pointSize = 10;
	COLORREF color = GetSysColor(COLOR_WINDOWTEXT);
	if (m_Font)
	{
		std::wstring n = AcpToWide(m_Font->Name.c_str());
		if (!n.empty()) face = n;
		int sz = m_Font->Size;
		if (sz > 0) pointSize = sz;
		color = ResolveColor(m_Font->Color);
		TFontStyles styles = m_Font->Style;
		if (styles.Contains(fsBold)) cf.dwEffects |= CFE_BOLD;
		if (styles.Contains(fsItalic)) cf.dwEffects |= CFE_ITALIC;
		if (styles.Contains(fsUnderline)) cf.dwEffects |= CFE_UNDERLINE;
		if (styles.Contains(fsStrikeOut)) cf.dwEffects |= CFE_STRIKEOUT;
	}
	cf.yHeight = pointSize * 20;
	cf.crTextColor = color;
	wcsncpy(cf.szFaceName, face.c_str(), LF_FACESIZE - 1);
	cf.szFaceName[LF_FACESIZE - 1] = 0;
	SendMessageW(m_Handle, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);
}

//----------------------------------------------------------------------------
void TRichEdit::UpdateWindowStyle()
{
	if (!m_Handle) return;
	DWORD style = (DWORD)GetWindowLongW(m_Handle, GWL_STYLE);
	style &= ~(DWORD)(ES_AUTOHSCROLL | WS_VSCROLL | WS_HSCROLL);
	if (!m_WordWrap) style |= ES_AUTOHSCROLL;
	if (m_ScrollBars == ssVertical || m_ScrollBars == ssBoth) style |= WS_VSCROLL;
	if (m_ScrollBars == ssHorizontal || m_ScrollBars == ssBoth) style |= WS_HSCROLL;
	SetWindowLongW(m_Handle, GWL_STYLE, (LONG)style);
	SetWindowPos(m_Handle, NULL, 0, 0, 0, 0,
		SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

//----------------------------------------------------------------------------
void TRichEdit::SyncFromEditorToLines()
{
	if (!m_Lines || m_Syncing || !m_Handle) return;
	m_Syncing = true;
	m_Lines->TStrings::setText(getText());
	m_Syncing = false;
}

//----------------------------------------------------------------------------
void TRichEdit::SyncFromLinesToEditor()
{
	if (!m_Lines || m_Syncing) return;
	if (!m_Handle)
	{
		CreateEditor();
		if (!m_Handle) return;
	}
	m_Syncing = true;
	setText(m_Lines->TStrings::getText());
	m_Syncing = false;
}

//----------------------------------------------------------------------------
void TRichEdit::setLines(TStrings* lines)
{
	if (!lines)
	{
		setText(AnsiString());
		return;
	}
	if (lines == m_Lines) setText(m_Lines->TStrings::getText());
	else setText(lines->getText());
}

TStrings* TRichEdit::getLines(void) const
{
	const_cast<TRichEdit*>(this)->SyncFromEditorToLines();
	return m_Lines;
}

//----------------------------------------------------------------------------
void TRichEdit::setSelLength(int v)
{
	if (!m_Handle) return;
	int s, e;
	GetSelRange(m_Handle, m_IsRichEdit, s, e);
	if (v < 0) v = 0;
	int len = GetWindowTextLengthW(m_Handle);
	if (s < 0) s = 0;
	if (s > len) s = len;
	if (s + v > len) v = len - s;
	SetSelRange(m_Handle, m_IsRichEdit, s, s + v);
}

int TRichEdit::getSelLength(void)const
{
	if (!m_Handle) return 0;
	int s, e;
	GetSelRange(m_Handle, m_IsRichEdit, s, e);
	return e - s;
}

//----------------------------------------------------------------------------
void TRichEdit::setSelText(AnsiString v)
{
	if (!m_Handle || m_ReadOnly) return;
	std::wstring w = AcpToWide(v.c_str());
	if (w.empty() && v.Length() != 0) return;
	SendMessageW(m_Handle, EM_REPLACESEL, TRUE, (LPARAM)(w.empty() ? L"" : w.c_str()));
	if (!m_Syncing) SyncFromEditorToLines();
}

AnsiString TRichEdit::getSelText(void) const
{
	if (!m_Handle) return AnsiString();
	int s, e;
	GetSelRange(m_Handle, m_IsRichEdit, s, e);
	if (e <= s) return AnsiString();
	if (m_IsRichEdit)
	{
		int len = GetWindowTextLengthW(m_Handle) + 2;
		std::wstring buf((size_t)len, L'\0');
		LRESULT n = SendMessageW(m_Handle, EM_GETSELTEXT, 0, (LPARAM)&buf[0]);
		if (n <= 0) return AnsiString();
		return WideToAcp(buf.c_str(), (int)n);
	}
	AnsiString full = getText();
	std::string str(full.c_str() ? full.c_str() : "");
	if (s < 0) s = 0;
	if (e > (int)str.size()) e = (int)str.size();
	if (e <= s) return AnsiString();
	return AnsiString(str.substr((size_t)s, (size_t)(e - s)).c_str());
}

//----------------------------------------------------------------------------
void TRichEdit::setSelStart(int v)
{
	if (!m_Handle) return;
	int s, e;
	GetSelRange(m_Handle, m_IsRichEdit, s, e);
	int len = GetWindowTextLengthW(m_Handle);
	int selLen = e - s;
	if (v < 0) v = 0;
	if (v > len) v = len;
	if (v + selLen > len) selLen = len - v;
	SetSelRange(m_Handle, m_IsRichEdit, v, v + selLen);
}

int TRichEdit::getSelStart(void)const
{
	if (!m_Handle) return 0;
	int s, e;
	GetSelRange(m_Handle, m_IsRichEdit, s, e);
	return s;
}

//----------------------------------------------------------------------------
AnsiString TRichEdit::getText() const
{
	if (!m_Handle) return AnsiString();
	int len = GetWindowTextLengthW(m_Handle);
	if (len <= 0) return AnsiString();
	std::wstring buf((size_t)len + 1, L'\0');
	int n = GetWindowTextW(m_Handle, &buf[0], len + 1);
	if (n <= 0) return AnsiString();
	return WideToAcp(buf.c_str(), n);
}

void TRichEdit::setText(AnsiString str)
{
	if (!m_Handle)
	{
		CreateEditor();
		if (!m_Handle) return;
	}
	if (m_IsRichEdit) ApplyFontFormat();
	std::wstring w = AcpToWide(str.c_str());
	SetWindowTextW(m_Handle, w.c_str());
	if (!m_Syncing)
	{
		if (m_Lines)
		{
			m_Syncing = true;
			m_Lines->TStrings::setText(str);
			m_Syncing = false;
		}
	}
	SetSelRange(m_Handle, m_IsRichEdit, 0, 0);
}

TColor TRichEdit::getColor() const
{
	return m_Color;
}

void TRichEdit::setColor(TColor val)
{
	m_Color = val;
	ApplyBackground();
	if (m_Handle) InvalidateRect(m_Handle, NULL, TRUE);
}

bool TRichEdit::getReadOnly() const
{
	return m_ReadOnly;
}

void TRichEdit::setReadOnly(bool v)
{
	m_ReadOnly = v;
	if (m_Handle) SendMessageW(m_Handle, EM_SETREADONLY, v ? TRUE : FALSE, 0);
}

bool TRichEdit::getWordWrap() const
{
	return m_WordWrap;
}

void TRichEdit::setWordWrap(bool v)
{
	m_WordWrap = v;
	UpdateWindowStyle();
}

TScrollStyle TRichEdit::getScrollBars() const
{
	return m_ScrollBars;
}

void TRichEdit::setScrollBars(TScrollStyle v)
{
	m_ScrollBars = v;
	UpdateWindowStyle();
}

bool TRichEdit::getVisible() const
{
	return m_EditVisible;
}

void TRichEdit::setVisible(bool v)
{
	m_EditVisible = v;
	if (m_Handle) ShowWindow(m_Handle, v ? SW_SHOW : SW_HIDE);
}

int TRichEdit::getLeft() const
{
	return m_EditLeft;
}

void TRichEdit::setLeft(int v)
{
	m_EditLeft = v;
	if (m_Handle) MoveWindow(m_Handle, m_EditLeft, m_EditTop,
		m_EditWidth > 0 ? m_EditWidth : 100, m_EditHeight > 0 ? m_EditHeight : 100, TRUE);
}

int TRichEdit::getTop() const
{
	return m_EditTop;
}

void TRichEdit::setTop(int v)
{
	m_EditTop = v;
	if (m_Handle) MoveWindow(m_Handle, m_EditLeft, m_EditTop,
		m_EditWidth > 0 ? m_EditWidth : 100, m_EditHeight > 0 ? m_EditHeight : 100, TRUE);
}

int TRichEdit::getWidth() const
{
	return m_EditWidth;
}

void TRichEdit::setWidth(int v)
{
	m_EditWidth = v;
	if (m_Handle) MoveWindow(m_Handle, m_EditLeft, m_EditTop,
		m_EditWidth > 0 ? m_EditWidth : 100, m_EditHeight > 0 ? m_EditHeight : 100, TRUE);
}

int TRichEdit::getHeight() const
{
	return m_EditHeight;
}

void TRichEdit::setHeight(int v)
{
	m_EditHeight = v;
	if (m_Handle) MoveWindow(m_Handle, m_EditLeft, m_EditTop,
		m_EditWidth > 0 ? m_EditWidth : 100, m_EditHeight > 0 ? m_EditHeight : 100, TRUE);
}
