/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "ui_layout.h"
#include "ui_internal.h"

static int MaxInt(int a, int b) { return a > b ? a : b; }

static UiLayout Layout(UiContext *ui, UiRect rect, UiLayoutAxis axis)
{
    return (UiLayout){rect, axis, 0, ui ? ui->theme.containerGap : 0};
}

UiLayout UiColumn(UiContext *ui, UiRect rect)
{
    return Layout(ui, rect, UI_LAYOUT_VERTICAL);
}

UiLayout UiRow(UiContext *ui, UiRect rect)
{
    return Layout(ui, rect, UI_LAYOUT_HORIZONTAL);
}

UiRect UiLayoutNext(UiContext *ui, UiLayout *layout, int pixels)
{
    if (!layout)
        return (UiRect){0};
    if (pixels <= 0)
        pixels = ui ? ui->theme.itemHeight : 0;
    UiRect result = layout->rect;
    if (layout->axis == UI_LAYOUT_VERTICAL)
    {
        result.y += layout->cursor;
        result.height = MaxInt(0, pixels);
    }
    else
    {
        result.x += layout->cursor;
        result.width = MaxInt(0, pixels);
    }
    layout->cursor += pixels + layout->gap;
    return result;
}

UiRect UiLayoutRemaining(const UiLayout *layout)
{
    if (!layout)
        return (UiRect){0};
    UiRect result = layout->rect;
    if (layout->axis == UI_LAYOUT_VERTICAL)
    {
        result.y += layout->cursor;
        result.height = MaxInt(0, result.height - layout->cursor);
    }
    else
    {
        result.x += layout->cursor;
        result.width = MaxInt(0, result.width - layout->cursor);
    }
    return result;
}

UiRect UiLayoutCell(UiRect rect, UiLayoutAxis axis, int index, int count, int gap)
{
    if (count <= 0 || index < 0 || index >= count)
        return (UiRect){0};
    if (gap < 0)
        gap = 0;
    int extent = axis == UI_LAYOUT_VERTICAL ? rect.height : rect.width;
    int available = MaxInt(0, extent - gap * (count - 1));
    int start = available * index / count + gap * index;
    int end = available * (index + 1) / count + gap * index;
    if (axis == UI_LAYOUT_VERTICAL)
        return (UiRect){rect.x, rect.y + start, rect.width, end - start};
    return (UiRect){rect.x + start, rect.y, end - start, rect.height};
}

void UiGroup(UiContext *ui, UiRect rect, UiContentFn draw, void *user)
{
    if (!ui)
        return;
    UiRect well = UiRectInset(rect, ui->theme.containerGap);
    UiIndent(ui, well, draw, user);
}

static const UiBox *BoxNextPreOrder(const UiBox *node)
{
    if (!node)
        return NULL;
    if (node->first_child)
        return node->first_child;
    while (node && !node->next_sibling)
        node = node->parent;
    return node ? node->next_sibling : NULL;
}

static bool IdInBoxTree(const UiBox *root, uint64_t id)
{
    for (const UiBox *b = root; b; b = BoxNextPreOrder(b))
    {
        if (b->id == id)
            return true;
    }
    return false;
}

static bool BoxContainsMouse(const UiBox *box, Vector2 mouse)
{
    return box && box->opaque_hit && UiPointInRect(mouse, box->rect) &&
           UiPointInRect(mouse, box->clip);
}

static bool BoxBeats(const UiBox *candidate, const UiBox *best)
{
    if (!best)
        return true;
    if (candidate->z_layer != best->z_layer)
        return candidate->z_layer > best->z_layer;
    return candidate->order >= best->order;
}

static const UiBox *TopHoveredBox(const UiContext *ui)
{
    if (!ui || !ui->state)
        return NULL;
    const UiState *state = ui->state;
    Vector2 mouse = state->input.mousePosition;
    const UiBox *best = NULL;

    for (const UiBox *b = state->boxRootFirst; b; b = BoxNextPreOrder(b))
    {
        if (BoxContainsMouse(b, mouse) && BoxBeats(b, best))
            best = b;
    }

    if (!state->boxFrameEnded)
    {
        for (const UiBox *p = state->prevBoxRoot; p; p = BoxNextPreOrder(p))
        {
            if (!BoxContainsMouse(p, mouse) || !BoxBeats(p, best))
                continue;
            if (p->id != 0 && IdInBoxTree(state->boxRootFirst, p->id))
                continue;
            best = p;
        }
    }
    return best;
}

UiBox *UiBoxPush(UiContext *ui, uint64_t id, UiRect rect, int z_layer, bool opaque_hit)
{
    if (!ui || !ui->state)
        return NULL;
    UiBox *box = UiArenaAlloc(ui, sizeof(*box), sizeof(void *));
    if (!box)
        return NULL;

    UiState *state = ui->state;
    UiBox *parent = state->boxCurrent;
    UiRect clip = rect;
    if (state->clip.active)
        clip = state->clip.rect;
    else if (state->screen.width > 0 && state->screen.height > 0)
        clip = state->screen;
    if (parent)
        clip = UiIntersectRect(parent->clip, clip);

    box->id = id;
    box->rect = rect;
    box->clip = clip;
    box->z_layer = z_layer;
    box->order = state->boxCount++;
    box->opaque_hit = opaque_hit;
    box->parent = parent;
    box->first_child = NULL;
    box->last_child = NULL;
    box->next_sibling = NULL;

    if (parent)
    {
        if (!parent->first_child)
            parent->first_child = box;
        else
            parent->last_child->next_sibling = box;
        parent->last_child = box;
    }
    else
    {
        if (!state->boxRootFirst)
            state->boxRootFirst = box;
        else
            state->boxRootLast->next_sibling = box;
        state->boxRootLast = box;
    }
    state->boxCurrent = box;
    return box;
}

void UiBoxPop(UiContext *ui)
{
    if (!ui || !ui->state || !ui->state->boxCurrent)
        return;
    ui->state->boxCurrent = ui->state->boxCurrent->parent;
}

uint64_t UiBoxHoveredId(const UiContext *ui)
{
    const UiBox *top = TopHoveredBox(ui);
    return top ? top->id : 0;
}

bool UiBoxHit(const UiContext *ui, const UiBox *box)
{
    if (!ui || !ui->state || !box || !box->opaque_hit)
        return false;
    Vector2 mouse = ui->state->input.mousePosition;
    if (!UiPointInRect(mouse, box->rect) || !UiPointInRect(mouse, box->clip))
        return false;
    return TopHoveredBox(ui) == box;
}
