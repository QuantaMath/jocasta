#include "doctest.h"

#include "search/fold.h"

using namespace jocasta;

TEST_CASE("fold maps Turkish letters to ASCII bases") {
    CHECK(fold("Çağrı Işık İSTANBUL") == "cagri isik istanbul");
    CHECK(fold("ŞEHİR") == "sehir");
    CHECK(fold("ığüşöç") == "igusoc");
    CHECK(fold("İ") == "i");
    CHECK(fold("I") == "i");
    CHECK(fold("öğrenci") == "ogrenci");
}

TEST_CASE("fold strips combining marks (NFKD residue)") {
    // "C" + combining cedilla, "ag" + combining breve, "ri"
    CHECK(fold("C\u0327ag\u0306ri") == "cagri");
    CHECK(fold("s\u0307") == "s");
}

TEST_CASE("fold keeps non-Latin scripts and lowercases Cyrillic") {
    CHECK(fold("Привет") == "привет");
    CHECK(fold("東京") == "東京");
}

TEST_CASE("fold applies NFKD so precomposed and decomposed spellings agree") {
    CHECK(fold("\u00e9") == fold("e\u0301"));
    CHECK(fold("\u03ac") == fold("\u03b1\u0301"));   // Greek alpha with tonos
    CHECK(fold("\u03ac") == "\u03b1");
    CHECK(fold("\u0439") == fold("\u0438\u0306"));   // Cyrillic short i
    CHECK(fold("\u0439") == "\u0438");
    CHECK(fold("\u01fa") == fold("A\u030a\u0301"));  // A with ring and acute
    CHECK(fold("\u01fa") == "a");
    CHECK(fold("\u1ebf") == fold("e\u0302\u0301"));  // Vietnamese e with circumflex and acute
    CHECK(fold("\u1ebf") == "e");
    CHECK(fold("\u1e9e") == "ss");                   // capital sharp S, case mapping only
    CHECK(fold("\u1e9e") == fold("SS"));
}

TEST_CASE("fold applies compatibility decomposition") {
    CHECK(fold("\ufb01") == "fi");   // ligature fi
}

TEST_CASE("fold is idempotent") {
    std::string once = fold("Çağrı İŞIK");
    CHECK(fold(once) == once);
}
