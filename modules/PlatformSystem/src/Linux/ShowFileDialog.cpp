#include "ShowFileDialog.hpp"

FileDialogResult ShowFileDialog(GLFWwindow*, FileDialogKind, const FileDialogParams&)
{
    return FileDialogResult{ .Status = FileDialogStatus::Failed, .File = {} };
}
