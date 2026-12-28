#include "maketex/build/BuildContext.h"

#include "maketex/build/Environment.h"
#include "maketex/build/JobName.h"

#include <utility>

namespace maketex::build {

EngineInvocation BuildContext::invocation() const
{
    return EngineInvocation {
        .texFile = options.texFile,
        .outputDir = outDir,
        .jobName = jobName,
        .haltOnError = options.haltOnError,
        .shellEscape = options.shellEscape,
        .synctex = options.synctex,
        .extraEnv = env,
    };
}

BuildContext makeBuildContext(const BuildOptions& options, EngineKind engine)
{
    auto [engineArguments, jobName] = splitJobName(options.engineArguments);
    BuildContext context {
        .options = options,
        .engine = engine,
        .outDir = options.resolvedOutputDir(),
        .jobName = options.jobName ? options.jobName : std::move(jobName),
        .env = searchPathEnv(options),
        .systemRoots = texSystemRootsFor(options),
    };
    context.readGuard = readGuardFor(options, context.systemRoots);
    context.options.engineArguments = std::move(engineArguments);
    return context;
}

ProcessRunner runnerFor(const BuildOptions& options, std::atomic<bool>* truncated)
{
    if (options.inheritEnvironment && !options.maxProcessOutputBytes)
        return options.processRunner;
    return [inner = options.processRunner, inherit = options.inheritEnvironment,
               maxOutput = options.maxProcessOutputBytes, truncated](const ProcessLaunchSpec& spec) {
        auto applied = spec;
        applied.inheritEnvironment = applied.inheritEnvironment && inherit;
        if (maxOutput)
            applied.limits.maxOutputBytes = maxOutput;
        auto result = inner ? inner(applied) : runSystemProcess(applied);
        if (truncated && result.outputTruncated)
            *truncated = true;
        return result;
    };
}

} // namespace maketex::build
