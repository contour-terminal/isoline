// arm64's i8x16.shuffle code before #537 made its emitter steps: each case of StepInterpreter_test.cpp's shuffleCases(),
// its module and its function as the C++ emitter (emitShuffle()) printed it. Never regenerated.
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
OrrSixteenBytes vf2:d vf1:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
DupElementSixteenBytes vf2:d vf0:u #0
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 17 17 17 17 17 17 17 17 17 17 17 17 17 17 17 17 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
DupElementSixteenBytes vf2:d vf1:u #1
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 10 11 10 11 10 11 10 11 10 11 10 11 10 11 10 11 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
DupElementEightHalfwords vf2:d vf0:u #5
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 28 29 28 29 28 29 28 29 28 29 28 29 28 29 28 29 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
DupElementEightHalfwords vf2:d vf1:u #6
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 8 9 10 11 8 9 10 11 8 9 10 11 8 9 10 11 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
DupElementFourWords vf2:d vf0:u #2
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 28 29 30 31 28 29 30 31 28 29 30 31 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
DupElementFourWords vf2:d vf1:u #3
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 8 9 10 11 12 13 14 15 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
DupElementTwoDoublewords vf2:d vf0:u #1
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
DupElementTwoDoublewords vf2:d vf1:u #0
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 16 1 17 2 18 3 19 4 20 5 21 6 22 7 23 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip1SixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 0 17 1 18 2 19 3 20 4 21 5 22 6 23 7 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip1SixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 16 17 2 3 18 19 4 5 20 21 6 7 22 23 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip1EightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 0 1 18 19 2 3 20 21 4 5 22 23 6 7 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip1EightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 16 17 18 19 4 5 6 7 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip1FourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 0 1 2 3 20 21 22 23 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip1FourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip1TwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip1TwoDoublewords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 8 24 9 25 10 26 11 27 12 28 13 29 14 30 15 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip2SixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 25 9 26 10 27 11 28 12 29 13 30 14 31 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip2SixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 8 9 24 25 10 11 26 27 12 13 28 29 14 15 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip2EightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 8 9 26 27 10 11 28 29 12 13 30 31 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip2EightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 8 9 10 11 24 25 26 27 12 13 14 15 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip2FourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 8 9 10 11 28 29 30 31 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip2FourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 8 9 10 11 12 13 14 15 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip2TwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 28 29 30 31 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip2TwoDoublewords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 2 4 6 8 10 12 14 16 18 20 22 24 26 28 30 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp1SixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 18 20 22 24 26 28 30 0 2 4 6 8 10 12 14 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp1SixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 4 5 8 9 12 13 16 17 20 21 24 25 28 29 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp1EightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 20 21 24 25 28 29 0 1 4 5 8 9 12 13 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp1EightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 8 9 10 11 16 17 18 19 24 25 26 27 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp1FourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 24 25 26 27 0 1 2 3 8 9 10 11 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp1FourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 1 3 5 7 9 11 13 15 17 19 21 23 25 27 29 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp2SixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 17 19 21 23 25 27 29 31 1 3 5 7 9 11 13 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp2SixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 2 3 6 7 10 11 14 15 18 19 22 23 26 27 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp2EightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 22 23 26 27 30 31 2 3 6 7 10 11 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp2EightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 4 5 6 7 12 13 14 15 20 21 22 23 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp2FourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 28 29 30 31 4 5 6 7 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Uzp2FourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 16 2 18 4 20 6 22 8 24 10 26 12 28 14 30 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn1SixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 0 18 2 20 4 22 6 24 8 26 10 28 12 30 14 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn1SixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 16 17 4 5 20 21 8 9 24 25 12 13 28 29 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn1EightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 0 1 20 21 4 5 24 25 8 9 28 29 12 13 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn1EightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 16 17 18 19 8 9 10 11 24 25 26 27 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn1FourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 0 1 2 3 24 25 26 27 8 9 10 11 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn1FourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 1 17 3 19 5 21 7 23 9 25 11 27 13 29 15 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn2SixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 17 1 19 3 21 5 23 7 25 9 27 11 29 13 31 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn2SixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 2 3 18 19 6 7 22 23 10 11 26 27 14 15 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn2EightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 2 3 22 23 6 7 26 27 10 11 30 31 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn2EightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 4 5 6 7 20 21 22 23 12 13 14 15 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn2FourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 4 5 6 7 28 29 30 31 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Trn2FourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
ExtSixteenBytes vf2:d vf0:u vf1:u #8
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 25 26 27 28 29 30 31 0 1 2 3 4 5 6 7 8 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
ExtSixteenBytes vf2:d vf1:u vf0:u #9
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 1 0 3 2 5 4 7 6 9 8 11 10 13 12 15 14 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev16SixteenBytes vf2:d vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 17 16 19 18 21 20 23 22 25 24 27 26 29 28 31 30 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev16SixteenBytes vf2:d vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 3 2 1 0 7 6 5 4 11 10 9 8 15 14 13 12 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev32SixteenBytes vf2:d vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 19 18 17 16 23 22 21 20 27 26 25 24 31 30 29 28 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev32SixteenBytes vf2:d vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 2 3 0 1 6 7 4 5 10 11 8 9 14 15 12 13 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev32EightHalfwords vf2:d vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 16 17 22 23 20 21 26 27 24 25 30 31 28 29 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev32EightHalfwords vf2:d vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 7 6 5 4 3 2 1 0 15 14 13 12 11 10 9 8 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev64SixteenBytes vf2:d vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 23 22 21 20 19 18 17 16 31 30 29 28 27 26 25 24 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev64SixteenBytes vf2:d vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 6 7 4 5 2 3 0 1 14 15 12 13 10 11 8 9 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev64EightHalfwords vf2:d vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 22 23 20 21 18 19 16 17 30 31 28 29 26 27 24 25 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev64EightHalfwords vf2:d vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 4 5 6 7 0 1 2 3 12 13 14 15 8 9 10 11 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev64FourWords vf2:d vf0:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 16 17 18 19 28 29 30 31 24 25 26 27 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev64FourWords vf2:d vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 4 5 6 7 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
InsElementWord vf2:ud #0 vf1:u #1
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 4 5 6 7 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
OrrSixteenBytes vf2:d vf1:u vf1:u
InsElementWord vf2:ud #1 vf0:u #1
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 24 25 4 5 6 7 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
InsElementHalfword vf2:ud #1 vf1:u #4
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 8 9 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
OrrSixteenBytes vf2:d vf1:u vf1:u
InsElementHalfword vf2:ud #2 vf0:u #4
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 23 3 4 5 6 7 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
InsElementByte vf2:ud #2 vf1:u #7
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 7 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
OrrSixteenBytes vf2:d vf1:u vf1:u
InsElementByte vf2:ud #3 vf0:u #7
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 22 21 15 15 22 6 14 30 13 22 9 26 21 5 23 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #2165675162623481110 #2240264927829366285
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 4 12 5 6 18 16 7 14 8 24 31 2 12 19 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1157994672933832728 #1372474319011581447
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 14 11 7 29 26 5 13 14 26 7 27 10 16 6 19 14 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1012471100942519054 #1014161007047280410
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 14 16 25 23 5 15 22 20 13 30 7 30 17 7 7 27 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1447360844782964750 #1947533133960650253
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 31 24 8 13 8 9 16 9 28 29 14 11 8 13 28 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #653031876151744543 #2241681042720038172
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 14 2 29 9 15 12 13 25 13 12 26 16 27 2 27 12 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1805112284362375694 #872293268083837965
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 25 28 20 21 5 29 14 0 30 22 24 20 3 28 28 2 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #3972557339630617 #152027286971356702
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 7 29 3 20 2 13 24 18 12 22 17 21 26 23 6 2 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1303806394700602631 #145829438726149644
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 10 24 4 8 10 11 16 26 24 12 13 15 8 17 12 22 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1878013182325561354 #1588663494864866328
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 12 25 23 19 11 30 13 29 22 2 15 23 16 18 13 19 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #2093362434710903052 #1372773321733505558
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 26 9 13 16 17 12 13 23 6 8 10 21 17 4 14 30 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1660997104992848154 #2165672942225721350
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 0 7 2 0 31 14 24 28 27 6 6 14 31 3 2 25 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #2024383558809945856 #1802006232815765019
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 28 10 1 22 25 7 9 20 12 30 22 12 20 17 9 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1443692959873698332 #2236337467765956108
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 31 26 9 8 6 26 25 14 21 9 14 20 18 19 14 21 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1015871804155697695 #1517171092837239061
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 21 13 24 21 11 8 2 15 21 16 14 0 8 8 0 0 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1081435704213900565 #8830453682197
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 25 29 29 13 20 0 23 22 5 21 24 20 0 1 14 17 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1591741079418117401 #1228920848167474437
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 19 28 4 4 30 9 31 17 8 7 21 30 15 19 18 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1233714847443852307 #2238872920406689544
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 3 12 11 28 15 23 11 24 13 8 13 8 20 31 15 24 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1732503835316521987 #1733638552455809037
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 12 13 0 16 1 29 6 27 29 6 16 3 14 27 2 29 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1947275779284929804 #2090262924048205341
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 18 12 0 21 22 14 22 22 11 2 11 29 16 3 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1015021855965319954 #220708314857281046
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 18 31 6 25 24 2 11 17 0 22 24 26 20 14 25 3 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1228077625910894354 #223225136031471104
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 21 20 23 5 21 10 23 11 15 15 7 4 12 4 4 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #799118544277541909 #2234915764736298767
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 14 5 15 31 22 30 4 14 24 1 19 5 22 18 23 26 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1009965296797025550 #1879991255234183448
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 19 19 22 14 16 18 16 18 24 25 7 27 25 28 7 21 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1301560152475177747 #1515210693786671384
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 1 24 7 13 26 10 28 6 13 19 23 12 11 29 25 3 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #440237970579462145 #223241589816234765
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 16 3 6 11 20 8 8 10 15 8 8 8 11 4 17 24 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #722836622370276112 #1734171776940247055
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 12 18 14 27 28 22 27 24 25 21 25 13 0 1 0 10 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1737006391250260492 #720577040110654745
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 29 7 25 3 25 14 11 16 27 4 25 18 8 3 29 15 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1156033229939607325 #1089030018091779099
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 4 15 4 21 5 10 20 29 16 14 29 5 19 14 19 9 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #2095310743577825028 #653881845751811600
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 3 2 11 24 22 14 31 22 0 27 22 23 26 4 9 9 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1594008281167888899 #651056131234732800
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 28 29 5 1 7 6 28 12 19 14 12 23 5 10 25 11 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #872579054954683676 #799681425812753939
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 30 22 13 1 21 12 21 10 7 4 4 6 6 21 20 31 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #726500199241684510 #2239438030324892679
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 30 9 30 13 6 16 25 27 6 28 31 20 22 26 28 18 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1952609531617741086 #1304946674159787014
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 14 4 27 8 6 8 29 27 4 23 11 20 10 25 23 16 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1953726635347477518 #1159422960147830532
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 15 28 1 1 9 31 13 13 6 19 0 19 7 23 12 10 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #940442020722318351 #723978959250789126
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 17 23 7 31 26 12 23 19 19 16 8 24 20 19 26 18 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1375581517514217233 #1304376019100635155
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 3 20 0 18 9 19 23 5 19 2 15 19 16 15 13 24 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #366782824331613187 #1733057993321153043
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 25 7 23 10 25 28 10 24 30 4 15 9 28 27 14 14 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1732227900546418457 #1012776773429953566
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 9 24 8 21 10 28 1 9 9 25 1 2 7 2 1 24 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #648830650946164745 #1729665961008634121
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 5 10 7 22 14 23 4 25 1 7 19 22 2 20 21 20 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1802591100121582085 #1447084854462318337
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 3 4 15 3 0 12 13 5 13 13 5 15 7 5 2 14 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #363960339077727235 #1009374794359311629
TblOneRegister vf2:d vf0:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 6 6 15 13 15 5 3 5 1 6 5 10 7 8 5 10 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #361137957321508358 #721992141588727297
TblOneRegister vf2:d vf0:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 10 2 8 15 10 6 2 12 6 15 5 5 8 15 11 7 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #865260718680179210 #507515910127685382
TblOneRegister vf2:d vf0:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 10 6 9 0 3 2 2 10 10 13 6 10 12 11 9 9 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #721141102241449482 #651063767467429130
TblOneRegister vf2:d vf0:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 2 12 9 13 5 15 4 14 9 7 1 10 14 2 3 8 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1009948730805783554 #577307436554192649
TblOneRegister vf2:d vf0:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 14 13 5 13 0 6 11 4 3 11 1 14 15 2 3 5 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #291333198183730446 #361134658802486019
TblOneRegister vf2:d vf0:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 5 12 7 1 15 9 7 9 3 4 1 6 8 13 9 0 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #650498631224724485 #2547602902025219
TblOneRegister vf2:d vf0:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 4 14 4 7 7 6 1 6 15 8 14 10 2 5 3 5 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #432633666456522244 #361137901436536847
TblOneRegister vf2:d vf0:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 25 24 24 16 19 22 24 23 22 31 19 28 26 29 19 21 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #506661568034375689 #361146731922132742
TblOneRegister vf2:d vf1:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 26 26 23 31 16 24 18 23 26 28 27 19 20 26 16 24 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #504974904564058634 #576471764650626058
TblOneRegister vf2:d vf1:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 17 27 26 22 19 24 17 20 26 21 19 25 16 28 24 23 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #288520660207667969 #506668152369906954
TblOneRegister vf2:d vf1:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 31 16 17 31 24 27 16 21 20 24 29 23 21 31 22 29 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #360300099429007375 #938454086620874756
TblOneRegister vf2:d vf1:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 26 27 25 28 31 24 16 16 21 22 24 28 27 19 17 28 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #8860719450890 #864975949413221893
TblOneRegister vf2:d vf1:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 29 23 19 20 17 16 17 23 26 23 23 28 21 25 25 19 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #504684637604480781 #218715974185453322
TblOneRegister vf2:d vf1:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 19 18 25 20 31 23 28 28 23 20 18 21 26 31 23 17 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #868076589249266179 #74044454583010311
TblOneRegister vf2:d vf1:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 26 28 22 16 29 23 27 31 28 23 27 24 17 23 22 22 (local.get 0) (local.get 1)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1083967887729101834 #434042115099133708
TblOneRegister vf2:d vf1:u vf3:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 23 27 24 3 18 25 15 5 0 5 30 14 16 29 4 31 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf2:d #8589934593 #17179869187
LoadVectorConstant vf4:d #364537659992316695 #2234943269876139264
TblTwoRegisters vf3:d vf0:u vf4:u vf2:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 27 30 6 28 8 19 0 8 24 22 1 27 27 3 18 20 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf2:d #8589934593 #17179869187
LoadVectorConstant vf4:d #576481677854252571 #1446221845291406872
TblTwoRegisters vf3:d vf0:u vf4:u vf2:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 2 10 8 2 2 0 4 6 8 11 7 1 9 14 9 2 (i8x16.shuffle 15 10 17 22 17 1 10 18 22 0 5 15 30 18 5 10 (local.get 0) (local.get 1)) (local.get 0)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #725377580958876945 #1224984596371869462
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 8 10 14 1 2 5 9 11 12 0 9 8 5 6 8 14 (i8x16.shuffle 21 17 21 15 1 14 11 24 1 26 9 17 19 1 17 13 (local.get 0) (local.get 1)) (local.get 0)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1232312931682683137 #1225272728397419795
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 15 6 1 1 0 6 2 7 11 15 1 3 15 8 6 14 (i8x16.shuffle 21 31 14 19 19 1 30 22 1 31 13 1 16 9 7 18 (local.get 0) (local.get 1)) (local.get 0)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1589240794573643282 #512848584708657665
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 7 6 5 4 3 2 1 0 15 14 13 12 11 10 9 8 (i8x16.shuffle 0 29 25 18 20 5 7 31 26 5 2 11 16 5 6 22 (local.get 0) (local.get 1)) (local.get 0)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #8190339760588575 #1874907066406340118
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 7 6 5 4 3 2 1 0 15 14 13 12 11 10 9 8 (i8x16.shuffle 26 12 3 14 21 24 6 11 31 31 29 28 21 6 7 12 (local.get 0) (local.get 1)) (local.get 0)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
LoadVectorConstant vf3:d #1876878503724975627 #2242543145902802700
TblTwoRegisters vf2:d vf0:u vf3:u vf1:u
B ?3
B ?3
)text" },
    { R"name((module (func (param v128 v128) (result v128) (i8x16.shuffle 8 9 10 11 12 13 14 15 0 1 2 3 4 5 6 7 (i8x16.shuffle 0 1 2 3 16 17 18 19 4 5 6 7 20 21 22 23 (local.get 0) (local.get 1)) (local.get 0)))))name",
      R"text(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Zip1FourWords vf2:d vf0:u vf1:u
ExtSixteenBytes vf3:d vf2:u vf2:u #8
B ?3
B ?3
)text" },
