#pragma once
#include <string>

// The game's localized texts.
//
// The text manager (global singleton) holds a list of tables, each an unordered map from the
// hash of a text key to the text in the current game language. Game data refers to texts by
// key: item records and character records store the key of their display name.
namespace text {

// Locates the text manager. Safe to call more than once.
bool Init();

// Looks a text up by its key. `out` is UTF-8, in the game's language. Returns false when the
// key is unknown or the texts are not loaded. Pure reads; safe from any thread.
bool Lookup(const std::string& key, std::string& out);
}  // namespace text
