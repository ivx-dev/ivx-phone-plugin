// Reading the phone's vCards (PBAP's pb and cch), in memory. Apache-2.0.
//
// Ported from TrailCurrentGodwit hmi/src/phonebook.cpp (https://github.com/trailcurrentoss/TrailCurrentGodwit, commit
// c63285a4e21ef073a00bd27c37c37ab3ef57e051): the parsing, unfolding, unescaping, the name from FN or N, the number key
// (the last ten digits), the owner's own first card skipped, the call types of X-IRMC-CALL-DATETIME. Under the MIT licence:
//
//   Copyright (c) 2026 TrailCurrent Open Source
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
//   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
//   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
//   persons to whom the Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
//   Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
//   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
//   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
//   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// Changed from Godwit: no addresses (ADR, IVX-IMP-003 v0.2 section 9); every number of a contact with its label, not only
// the mobile one; plain C++ in place of Qt.
#pragma once

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

namespace phone::vcard {

struct Number { std::string label, number; };
struct Contact { std::string name; std::vector<Number> numbers; };
enum class Kind { In, Out, Missed };
struct Recent { Kind kind = Kind::In; std::string number, name; std::time_t when = 0; };

// The last ten digits: what identifies a number whatever its formatting and country code (Godwit's key()).
std::string key(const std::string& number);
// pb: the contacts, the phone owner's own first card left out, those without a number left out, by name.
std::vector<Contact> contacts(const std::string& text);
// cch: the recent calls, newest first as the phone gives them, at most `most`.
std::vector<Recent> recents(const std::string& text, size_t most = 30);

}  // namespace phone::vcard
