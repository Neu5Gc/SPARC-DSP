#include "../example/Wave.h"
#include <iostream>

namespace
{
template<class F> void reject(F fn)
{
    try { fn(); }
    catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Malformed WAV accepted");
}
}

int main(int argc, char** argv) try
{
    wave::check(argc == 2, "Expected temporary test path");
    const std::filesystem::path path(argv[1]);
    wave::check(!std::filesystem::exists(path), "Test path already exists");
    reject([&]{ wave::write(path, {}, 48000, 3); });
    reject([&]{ wave::write(path, {{1},{1,2}}, 48000, 3); });
    reject([&]{ wave::write(path, {{1},{0}}, 48000, 0x607); });
    {
        wave::OutputFile unfinished(path);
        std::fputc(0,unfinished.get());
    }
    wave::check(!std::filesystem::exists(path), "Partial output retained");
    const wave::Audio input{{.5f,-.25f},{-.125f,1.125f}};
    wave::write(path,input,48000,3);
    reject([&]{ wave::write(path, {{1},{0}},48000,3); });
    wave::check(wave::read(path).channels == input, "Float WAV clipped or overwritten");
    const auto corrupt = [&](int offset, char value)
    {
        std::fstream file(path,std::ios::in | std::ios::out | std::ios::binary);
        const int old = file.seekg(offset).get();
        file.seekp(offset).put(value).flush();
        wave::check(bool(file), "Cannot perturb fixture");
        reject([&]{ wave::read(path); });
        file.seekp(offset).put(char(old)).flush();
        wave::check(bool(file), "Cannot restore fixture");
    };
    corrupt(28,1);  // byteRate
    corrupt(36,24); // cbSize
    corrupt(40,7);  // mask
    corrupt(44,4);  // unknown subtype
    wave::check(wave::read(path).channels == input, "Restored samples differ");
    std::filesystem::remove(path);
}
catch(const std::exception& e)
{
    std::cerr << e.what() << '\n';
    return 1;
}
