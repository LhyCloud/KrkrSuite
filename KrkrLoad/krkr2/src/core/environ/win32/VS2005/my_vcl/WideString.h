#pragma once

#include <windows.h>
#include <oleauto.h>

// Minimal WideString compatibility class for the VS2005 my_vcl port.
// TJS2 uses this only when TJS_SUPPORT_VCL is defined.
class WideString
{
public:
	WideString() : bstr_(NULL) {}
	WideString(const WideString& s) : bstr_(NULL)
	{
		if(s.bstr_) bstr_ = SysAllocStringLen(s.bstr_, SysStringLen(s.bstr_));
	}
	WideString(const wchar_t* s) : bstr_(NULL)
	{
		if(s) bstr_ = SysAllocString(s);
	}
	~WideString()
	{
		if(bstr_) SysFreeString(bstr_);
	}

	WideString& operator=(const WideString& s)
	{
		if(this != &s)
		{
			if(bstr_) SysFreeString(bstr_);
			bstr_ = NULL;
			if(s.bstr_) bstr_ = SysAllocStringLen(s.bstr_, SysStringLen(s.bstr_));
		}
		return *this;
	}
	WideString& operator=(const wchar_t* s)
	{
		if(bstr_) SysFreeString(bstr_);
		bstr_ = NULL;
		if(s) bstr_ = SysAllocString(s);
		return *this;
	}

	bool IsEmpty() const { return bstr_ == NULL || SysStringLen(bstr_) == 0; }
	BSTR c_bstr() const { return bstr_; }
	unsigned int Length() const { return bstr_ ? SysStringLen(bstr_) : 0; }
	void Attach(BSTR b) { if(bstr_) SysFreeString(bstr_); bstr_ = b; }
	BSTR Detach() { BSTR b = bstr_; bstr_ = NULL; return b; }
	operator const wchar_t*() const { return bstr_ ? bstr_ : L""; }

private:
	BSTR bstr_;
};
