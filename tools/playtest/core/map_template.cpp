// Writes the map.json of a map editor template: map_template <id> <game data folder> <out>
// Compiled by runner/game.py from the sources of the tested worktree, so it is that build's template.
#include "templates.h"

#include <cstdio>
#include <cstring>
#include <fstream>

int main(int argc, char** argv)
{
	if (argc != 4) return 2;
	nm::setTemplateDataDir(argv[2]);
	for (const nm::TemplateInfo& info : nm::mapTemplates()) {
		if (std::strcmp(info.id, argv[1]) != 0) continue;
		std::ofstream out(argv[3], std::ios::binary);
		out << nectar::writeMapDoc(info.build());
		return out.good() ? 0 : 1;
	}
	std::printf("no template %s. Known:", argv[1]);
	for (const nm::TemplateInfo& info : nm::mapTemplates()) std::printf(" %s", info.id);
	std::printf("\n");
	return 1;
}
