#pragma once

#include <QCoreApplication>
#include <vector>

namespace pp {

template<class Command>
int runWithWideArguments(int argc, char* argv[], Command run) {
    QCoreApplication application(argc, argv);
    const auto args = application.arguments();
    std::vector<std::wstring> storage;
    storage.reserve(size_t(args.size()));
    for (const auto& arg : args)
        storage.push_back(arg.toStdWString());
    std::vector<wchar_t*> pointers;
    pointers.reserve(storage.size());
    for (auto& arg : storage)
        pointers.push_back(arg.data());
    return run(int(pointers.size()), pointers.data());
}

} // namespace pp
