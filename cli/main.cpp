#include "CliArgs.h"
#include "Config.h"
#include "EffectiveOptions.h"
#include "SignalStop.h"
#include "TerminalText.h"
#include "commands/BuildCommand.h"
#include "commands/CleanCommand.h"
#include "commands/DoctorCommand.h"
#include "commands/UpdateCommand.h"
#include "commands/VersionCommand.h"
#include "commands/WatchCommand.h"

#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace maketex::cli;

static int run(int argc, char* argv[], const std::stop_token& stop)
{
    auto args = normalizeArgv(std::vector<std::string>(argv + 1, argv + argc));

    auto parsed = parseCliArgs(args);
    if (!parsed.args) {
        if (!parsed.error.empty())
            std::cerr << "maketex: " << terminalSafe(parsed.error) << "\n";
        return parsed.exitCode;
    }

    // These need no document or config.
    if (parsed.args->command == Command::Version)
        return runVersionCommand(std::cout);
    if (parsed.args->command == Command::Update)
        return runUpdateCommand({ .checkOnly = parsed.args->updateCheck,
            .force = parsed.args->updateForce,
            .stop = stop });

    std::optional<Config> config;
    if (!parsed.args->noConfig) {
        std::optional<fs::path> configPath = parsed.args->configPath;
        if (!configPath)
            configPath = findConfigFile(configSearchDir(*parsed.args));
        if (configPath) {
            auto loaded = loadConfig(*configPath);
            if (!loaded) {
                std::cerr << "maketex: " << terminalSafe(loaded.error()) << "\n";
                return kExitUsage;
            }
            for (const auto& warning : loaded->warnings)
                std::cerr << "maketex: warning: " << terminalSafe(warning) << "\n";
            config = std::move(*loaded);
        }
    }

    auto options = assembleOptions(*parsed.args, config);
    if (!options) {
        std::cerr << "maketex: " << terminalSafe(options.error()) << "\n";
        return kExitUsage;
    }

    for (const auto& warning : options->warnings)
        std::cerr << "maketex: warning: " << terminalSafe(warning) << "\n";
    // doctor lists them in its report.
    if (options->extras.verbose && options->command != Command::Doctor)
        printSettings(*options, std::cerr);

    options->build.stopToken = stop;

    switch (options->command) {
    case Command::Build:
        return runBuildCommand(*options);
    case Command::Watch:
        return runWatchCommand(*options);
    case Command::Clean:
        return runCleanCommand(*options);
    case Command::Doctor:
        return runDoctorCommand(*options);
    case Command::Update:
    case Command::Version:
        break; // handled above
    }
    return 1;
}

int main(int argc, char* argv[])
{
    try {
        // Before any other thread exists, so every thread inherits the mask.
        SignalStop signals;
        int code = run(argc, argv, signals.token());
        // Stopped by a signal: the shell convention, 128 + signal number.
        if (int sig = signals.received())
            return 128 + sig;
        return code;
    } catch (const std::exception& e) {
        // Spawn failures (latex not installed), database errors, etc.
        std::cerr << "maketex: " << terminalSafe(e.what()) << "\n";
        return kExitEnvironment;
    }
}
