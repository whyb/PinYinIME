#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>
#include "installer_resources.h"
#include <string>
#include <algorithm>

namespace installer_theme {
struct Palette {
    COLORREF window = RGB(244, 247, 243);
    COLORREF title = RGB(251, 252, 250);
    COLORREF card = RGB(255, 255, 255);
    COLORREF border = RGB(224, 232, 223);
    COLORREF borderStrong = RGB(207, 220, 206);
    COLORREF text = RGB(35, 52, 39);
    COLORREF muted = RGB(104, 120, 106);
    COLORREF accent = RGB(45, 105, 67);
    COLORREF accentHover = RGB(36, 91, 57);
    COLORREF accentSoft = RGB(228, 241, 231);
    COLORREF danger = RGB(177, 57, 57);
    COLORREF dangerSoft = RGB(253, 237, 237);
    COLORREF success = RGB(47, 132, 78);
};
inline Palette& Colors() { static Palette p; return p; }
inline int Dpi(HWND hwnd) { HDC dc=GetDC(hwnd); int d=dc?GetDeviceCaps(dc,LOGPIXELSY):96; if(dc)ReleaseDC(hwnd,dc); return d?d:96; }
inline int Scale(HWND hwnd,int v){return MulDiv(v,Dpi(hwnd),96);} 
inline RECT DluRect(HWND hwnd,int l,int t,int r,int b){RECT x{l,t,r,b};MapDialogRect(hwnd,&x);return x;}
inline void FillRectColor(HDC dc,const RECT& r,COLORREF c){HBRUSH b=CreateSolidBrush(c);FillRect(dc,&r,b);DeleteObject(b);} 
inline void FillRoundRect(HDC dc,const RECT& r,int radius,COLORREF fill,COLORREF border=CLR_INVALID){
 HBRUSH b=CreateSolidBrush(fill);HPEN p=CreatePen(PS_SOLID,1,border==CLR_INVALID?fill:border);
 HGDIOBJ ob=SelectObject(dc,b);HGDIOBJ op=SelectObject(dc,p);RoundRect(dc,r.left,r.top,r.right,r.bottom,radius,radius);
 SelectObject(dc,op);SelectObject(dc,ob);DeleteObject(p);DeleteObject(b);}
inline void DrawTextLine(HDC dc,const std::wstring& s,const RECT& r,HFONT f,COLORREF c,UINT flags){
 HGDIOBJ old=SelectObject(dc,f);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,c);RECT x=r;
 DrawTextW(dc,s.c_str(),(int)s.size(),&x,flags);SelectObject(dc,old);}
inline HBRUSH WindowBrush(){static HBRUSH b=CreateSolidBrush(Colors().window);return b;}
inline HFONT CreateUiFont(HWND hwnd,int px,int weight){return CreateFontW(-Scale(hwnd,px),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Microsoft YaHei UI");}

struct FontSet { HFONT body=nullptr; HFONT bold=nullptr; HFONT smallFont=nullptr; HFONT title=nullptr; };
inline FontSet* GetFonts(HWND hwnd){return reinterpret_cast<FontSet*>(GetPropW(hwnd,L"PinyinThemeFonts"));}
inline void SetChildFont(HWND child,HFONT font){SendMessageW(child,WM_SETFONT,(WPARAM)font,TRUE);}
inline void Apply(HWND hwnd){
 FontSet* f=new FontSet();f->body=CreateUiFont(hwnd,13,FW_NORMAL);f->bold=CreateUiFont(hwnd,13,FW_BOLD);
 f->smallFont=CreateUiFont(hwnd,12,FW_NORMAL);f->title=CreateUiFont(hwnd,18,FW_BOLD);
 SetPropW(hwnd,L"PinyinThemeFonts",(HANDLE)f);
 EnumChildWindows(hwnd,[](HWND child,LPARAM p)->BOOL{FontSet* set=(FontSet*)p;wchar_t cls[64]={};GetClassNameW(child,cls,64);
  HFONT font=_wcsicmp(cls,L"Button")==0?set->bold:set->body;SetChildFont(child,font);return TRUE;},(LPARAM)f);
 SetChildFont(GetDlgItem(hwnd,IDC_HEADER_TITLE),f->bold);SetChildFont(GetDlgItem(hwnd,IDC_HEADER_SUBTITLE),f->smallFont);
 SetChildFont(GetDlgItem(hwnd,IDC_WELCOME_TITLE),f->title);SetChildFont(GetDlgItem(hwnd,IDC_PROGRESS_TITLE),f->title);
 SetChildFont(GetDlgItem(hwnd,IDC_FINISH_TITLE),f->title);SetChildFont(GetDlgItem(hwnd,IDC_CONFIRM_TITLE),f->title);
 RECT wr;GetWindowRect(hwnd,&wr);int w=wr.right-wr.left,h=wr.bottom-wr.top;
 HRGN region=CreateRoundRectRgn(0,0,w+1,h+1,Scale(hwnd,28),Scale(hwnd,28));if(region)SetWindowRgn(hwnd,region,TRUE);
 SendDlgItemMessageW(hwnd,IDC_PROGRESS_BAR,PBM_SETBARCOLOR,0,Colors().accent);
 SendDlgItemMessageW(hwnd,IDC_PROGRESS_BAR,PBM_SETBKCOLOR,0,Colors().card);
}
inline void Cleanup(HWND hwnd){FontSet* f=GetFonts(hwnd);if(!f)return;DeleteObject(f->body);DeleteObject(f->bold);DeleteObject(f->smallFont);DeleteObject(f->title);delete f;RemovePropW(hwnd,L"PinyinThemeFonts");}

inline void PaintShell(HWND hwnd,HDC dc,bool compact){
 RECT client;GetClientRect(hwnd,&client);FillRectColor(dc,client,Colors().window);
 RECT header=DluRect(hwnd,0,0,420,54);FillRectColor(dc,header,Colors().title);
 RECT line=DluRect(hwnd,0,53,420,54);FillRectColor(dc,line,Colors().border);
 RECT card=DluRect(hwnd,16,64,404,compact?216:232);FillRoundRect(dc,card,Scale(hwnd,10),Colors().card,Colors().border);
 HPEN pen=CreatePen(PS_SOLID,1,Colors().borderStrong);HGDIOBJ oldPen=SelectObject(dc,pen);HGDIOBJ oldBrush=SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
 RoundRect(dc,client.left,client.top,client.right,client.bottom,Scale(hwnd,28),Scale(hwnd,28));SelectObject(dc,oldBrush);SelectObject(dc,oldPen);DeleteObject(pen);
}

inline void DrawOwnerButton(const DRAWITEMSTRUCT& item){
 FontSet* fonts=GetFonts(item.hwndItem); if(!fonts)return;
 const bool primary=item.CtlID==IDC_PRIMARY_BUTTON, close=item.CtlID==IDC_CLOSE_BUTTON;
 const bool checked=SendMessageW(item.hwndItem,BM_GETCHECK,0,0)==BST_CHECKED;
 wchar_t text[256]={}; GetWindowTextW(item.hwndItem,text,256);
 if(close){ FillRoundRect(item.hDC,item.rcItem,Scale(item.hwndItem,8),Colors().card); HPEN pen=CreatePen(PS_SOLID,1,Colors().muted); HGDIOBJ op=SelectObject(item.hDC,pen); int cx=(item.rcItem.left+item.rcItem.right)/2,cy=(item.rcItem.top+item.rcItem.bottom)/2,r=Scale(item.hwndItem,5); MoveToEx(item.hDC,cx-r,cy-r,nullptr);LineTo(item.hDC,cx+r,cy+r);MoveToEx(item.hDC,cx+r,cy-r,nullptr);LineTo(item.hDC,cx-r,cy+r);SelectObject(item.hDC,op);DeleteObject(pen);return; }
 if(item.CtlID==IDC_CREATE_START_MENU||item.CtlID==IDC_CREATE_DESKTOP||item.CtlID==IDC_LAUNCH_SETTINGS||item.CtlID==IDC_PRESERVE_DATA){
  int box=Scale(item.hwndItem,15),x=item.rcItem.left,y=(item.rcItem.top+item.rcItem.bottom-box)/2; RECT br{x,y,x+box,y+box};
  FillRoundRect(item.hDC,br,Scale(item.hwndItem,4),checked?Colors().accent:Colors().card,checked?Colors().accent:Colors().borderStrong);
  if(checked){HPEN p=CreatePen(PS_SOLID,2,RGB(255,255,255));HGDIOBJ op=SelectObject(item.hDC,p);MoveToEx(item.hDC,x+3,y+8,nullptr);LineTo(item.hDC,x+6,y+11);LineTo(item.hDC,x+12,y+4);SelectObject(item.hDC,op);DeleteObject(p);}
  RECT tr{x+box+Scale(item.hwndItem,8),item.rcItem.top,item.rcItem.right,item.rcItem.bottom}; DrawTextLine(item.hDC,text,tr,fonts->body,Colors().text,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS); return; }
 COLORREF fill=primary?Colors().accent:Colors().card, border=primary?Colors().accent:Colors().borderStrong; COLORREF tc=primary?RGB(255,255,255):Colors().text;
 if(item.itemState&ODS_SELECTED){fill=primary?Colors().accentHover:Colors().accentSoft;} if(item.itemState&ODS_DISABLED){fill=Colors().border;border=Colors().border;tc=Colors().muted;}
 FillRoundRect(item.hDC,item.rcItem,Scale(item.hwndItem,7),fill,border); RECT tr=item.rcItem; DrawTextLine(item.hDC,text,tr,fonts->bold,tc,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS);
}

inline HBRUSH ControlColor(HWND hwnd,UINT msg,HDC dc,LPARAM child){ Palette& c=Colors(); int id=GetDlgCtrlID((HWND)child); if(msg==WM_CTLCOLORDLG)return WindowBrush(); if(msg==WM_CTLCOLORSTATIC||msg==WM_CTLCOLORBTN){SetBkMode(dc,TRANSPARENT);SetTextColor(dc,(id==IDC_HEADER_SUBTITLE||id==IDC_MODE_HINT||id==IDC_PROGRESS_STATUS||id==IDC_FINISH_MESSAGE||id==IDC_CONFIRM_MESSAGE||id==IDC_FINISH_DETAIL)?c.muted:c.text);return (HBRUSH)GetStockObject(HOLLOW_BRUSH);} if(msg==WM_CTLCOLOREDIT||msg==WM_CTLCOLORLISTBOX){SetBkColor(dc,c.card);SetTextColor(dc,c.text);static HBRUSH edit=CreateSolidBrush(c.card);return edit;} return WindowBrush(); }
inline bool HandleDrawItem(const DRAWITEMSTRUCT& item){ if(item.CtlType!=ODT_BUTTON)return false; DrawOwnerButton(item); return true; }
inline void ToggleCheck(HWND dialog,int id){ int now=IsDlgButtonChecked(dialog,id); CheckDlgButton(dialog,id,now==BST_CHECKED?BST_UNCHECKED:BST_CHECKED); InvalidateRect(GetDlgItem(dialog,id),nullptr,TRUE); }
inline bool IsCaptionPoint(HWND hwnd,LPARAM lp){ POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; ScreenToClient(hwnd,&pt); return pt.y>=0&&pt.y<Scale(hwnd,54); }
inline void Paint(HWND hwnd,bool compact){ PAINTSTRUCT ps{}; HDC dc=BeginPaint(hwnd,&ps); PaintShell(hwnd,dc,compact); EndPaint(hwnd,&ps); }

} // namespace installer_theme







