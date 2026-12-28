#include "maketex/DriverResult.h"

namespace maketex {

std::string_view failureKindName(FailureKind kind)
{
    switch (kind) {
    case FailureKind::None:
        return "";
    case FailureKind::Cancelled:
        return "cancelled";
    case FailureKind::TimedOut:
        return "timeout";
    case FailureKind::MissingProgram:
        return "missing-program";
    case FailureKind::EngineFailed:
        return "engine-failed";
    case FailureKind::ToolFailed:
        return "tool-failed";
    case FailureKind::UnreadableFile:
        return "unreadable-file";
    case FailureKind::NotConverged:
        return "not-converged";
    case FailureKind::DiagnosticPolicy:
        return "diagnostic-policy";
    case FailureKind::OutsideProject:
        return "outside-project";
    case FailureKind::InvalidOptions:
        return "invalid-options";
    case FailureKind::Environment:
        return "environment";
    }
    return "";
}

} // namespace maketex
