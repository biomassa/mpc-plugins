// The choice names of every choice parameter, as JSON (name -> list). make_skin.py uses it for the lists whose
// value text the host simulator cannot read (3.1.0: the note controls show "-" while no note is selected).
// Built and run by make_skin.py on the build machine.
#define SCALASEQ_TEST 1
#define SEQBUS_NAME "/blackdingus-seqbus-skin-ssq"
#include "../src/ScalaSeq.cpp"

#include <cstdio>

static void put(const std::string& s)
{
    std::putchar('"');
    for (char c : s) { if (c == '"' || c == '\\') std::putchar('\\'); std::putchar(c); }
    std::putchar('"');
}

int main()
{
    ScalaSeq p;
    std::printf("{");
    bool first = true;
    for (int i = 0; i < p.numParams(); ++i)
    {
        const auto& ch = p.param(i).choices;
        if (ch.empty()) continue;
        std::printf(first ? "\n" : ",\n");
        first = false;
        put(p.param(i).name);
        std::printf(": [");
        for (size_t k = 0; k < ch.size(); ++k) { if (k) std::printf(", "); put(ch[k]); }
        std::printf("]");
    }
    std::printf("\n}\n");
    return 0;
}
