#pragma once

namespace bmvr
{
    // Raises materialsystem's queued render context vertex space (16 -> 24 MB) and command queue (8 -> 16 MB) before the contexts are
    // created: at once if materialsystem.dll is loaded, else when it loads. Call from DLL attach.
    void StartQueuedRenderSpacePatch();
    // Logs the result once (and notes a missing offset if the patch could not be applied).
    void ReportQueuedRenderSpace();
}
