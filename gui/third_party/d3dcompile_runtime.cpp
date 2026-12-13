#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3dcompiler.h>
extern "C" HRESULT WINAPI D3DCompile(LPCVOID src,SIZE_T len,LPCSTR name,const D3D_SHADER_MACRO* defs,ID3DInclude* inc,LPCSTR entry,LPCSTR target,UINT flags1,UINT flags2,ID3DBlob** code,ID3DBlob** err){
 using Fn=HRESULT (WINAPI*)(LPCVOID,SIZE_T,LPCSTR,const D3D_SHADER_MACRO*,ID3DInclude*,LPCSTR,LPCSTR,UINT,UINT,ID3DBlob**,ID3DBlob**);
 static Fn fn=[](){HMODULE h=LoadLibraryW(L"d3dcompiler_47.dll");return h?(Fn)GetProcAddress(h,"D3DCompile"):nullptr;}();
 return fn?fn(src,len,name,defs,inc,entry,target,flags1,flags2,code,err):E_NOINTERFACE;
}
