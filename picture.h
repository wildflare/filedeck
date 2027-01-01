/* 画像のプレビュー: 読んで、枠に収まる大きさに縮め、端末に送る文字列（Sixel か、色を付けた「▀」）にする。
   いつ・どこに出すかは main.c が決める */
#ifndef PICTURE_H
#define PICTURE_H
#include <stdbool.h>
#include <stddef.h>

/* 画像なら大きさ（点。向きの情報を反映した後）を入れて true。頭だけを読む */
bool picture_info(const char *path, int *w, int *h);

/* 端末に、画像を出せるかと1文字の大きさを聞く（2回目からは何もしない）。答えを待つ間に打たれたキーは extra に入る */
void picture_ask(char *extra, size_t size);
/* 窓の大きさ・文字の大きさが変わったかもしれない: 次の picture_ask でもう一度聞く */
void picture_ask_again(void);

/* 読んで cols 桁 × rows 行に収まる文字列を作る。読んでいる途中でキーが押されたら PICTURE_STOPPED。
   *out は free する。カーソルのある所を左上として描き、カーソルの位置は決まっていない所に残る */
typedef enum { PICTURE_OK, PICTURE_STOPPED, PICTURE_FAILED } PictureResult;
PictureResult picture_make(const char *path, int cols, int rows, char **out, size_t *len);

#endif
