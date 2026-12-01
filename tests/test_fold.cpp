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

TEST_CASE("fold is idempotent") {
    std::string once = fold("Çağrı İŞIK");
    CHECK(fold(once) == once);
}
