// The DLL of tool_helper.exe, so that the tests have a tool of more than one file.
extern "C" __declspec(dllexport) char ToolHelperMark()
{
    return '!';
}
