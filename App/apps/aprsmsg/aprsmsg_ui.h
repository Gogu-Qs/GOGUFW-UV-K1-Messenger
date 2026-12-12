/* SPDX-License-Identifier: Apache-2.0 */
#ifndef APRSMSG_UI_H
#define APRSMSG_UI_H

/* Match Messenger's four content rows and its narrow selection counter. */
#define MSG_LIST_ROWS 4u
#define MSG_LIST_Y(row) (11u + (row) * 9u)

static inline void message_list_header(const gogu_api_t *g, const char *title,
                                uint8_t selection, uint8_t count)
{
    const char badge[] = { '0' + selection, '/', '0' + count, '\0' };
    g->draw_header(title, badge);
    g->draw_dotted(9u);
}

#endif
