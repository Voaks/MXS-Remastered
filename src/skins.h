// skins.h
//   The skin & gear selector (EXPERIMENTAL tab): the bike skins, gear, helmets and wheels installed for the
//   game, and putting one on. The game finds a skin by its file's name, in its .saf packs and its folders:
//   "<bike model>-<name>.png" for a bike (the model the bike is drawn with: fc450(2017) -> fc450v2016),
//   "rider_body-<name>.png" gear, "rider_head-<name>.png" a helmet, "wheels-<name>.png" wheels - each
//   maybe scrambled (".png.scram"). Its settings (and every setup) name the one you ride with by <name>:
//   bike_texture, rider_texture, head_texture, wheel_texture. Only the files' names are read (the packs'
//   indexes, the folders' listings), on a thread of its own; nothing is unpacked or unscrambled.
//   Putting one on changes that line of your own setup and has the game read it back (setups.h
//   ChangeOwnLines): as the game's own menu does, it shows once you rejoin.
#pragma once

#include <string>
#include <vector>

namespace mxcam {
namespace skins {

enum Kind { kBike = 0, kGear = 1, kHelmet = 2, kWheels = 3, kKinds = 4 };

struct Skin {
    std::string name;            // what the game's settings call it
    std::string from;            // the pack or folder it's in (for the list)
    bool        scrambled = false;
};

// The installed skins of a kind, by name (bikes: those for the bike you ride, when it's known). The first
// call starts the scan; Rescan scans again (a pack installed while the game runs).
const std::vector<Skin>& List(Kind kind);
bool Scanning();
void Rescan();

// The bike you ride (the game's bike= setting) and the model its skins are named for ("" not known).
const std::string& Bike();
const std::string& Model();

// What you ride with now: the game's settings as it last wrote them, or the one last put on here.
std::string Current(Kind kind);

// Puts a skin on (setups::ChangeOwnLines). False: not now (the console busy, not on a track).
bool PutOn(Kind kind, const std::string& name, double now);

// The setting a kind is (bike_texture...), and its name for the menu ("BIKE SKIN").
const char* Setting(Kind kind);
const char* KindName(Kind kind);

}  // namespace skins
}  // namespace mxcam
