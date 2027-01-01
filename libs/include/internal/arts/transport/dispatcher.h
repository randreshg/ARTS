/******************************************************************************
** This material was prepared as an account of work sponsored by an agency   **
** of the United States Government.  Neither the United States Government    **
** nor the United States Department of Energy, nor Battelle, nor any of      **
** their employees, nor any jurisdiction or organization that has cooperated **
** in the development of these materials, makes any warranty, express or     **
** implied, or assumes any legal liability or responsibility for the accuracy,*
** completeness, or usefulness or any information, apparatus, product,       **
** software, or process disclosed, or represents that its use would not      **
** infringe privately owned rights.                                          **
**                                                                           **
** Reference herein to any specific commercial product, process, or service  **
** by trade name, trademark, manufacturer, or otherwise does not necessarily **
** constitute or imply its endorsement, recommendation, or favoring by the   **
** United States Government or any agency thereof, or Battelle Memorial      **
** Institute. The views and opinions of authors expressed herein do not      **
** necessarily state or reflect those of the United States Government or     **
** any agency thereof.                                                       **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                     for the                               **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
** You may obtain a copy of the License at                                   **
**                                                                           **
**    https://www.apache.org/licenses/LICENSE-2.0                            **
**                                                                           **
** Unless required by applicable law or agreed to in writing, software       **
** distributed under the License is distributed on an "AS IS" BASIS, WITHOUT **
** WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the  **
** License for the specific language governing permissions and limitations   **
******************************************************************************/
#ifndef ARTS_TRANSPORT_DISPATCHER_H
#define ARTS_TRANSPORT_DISPATCHER_H
#ifdef __cplusplus
extern "C" {
#endif
#include "arts/system/config.h"
#include "arts/transport/protocol.h"
#include <stdbool.h>

/* Route a packet received from the wire to its handler. */
void arts_transport_dispatch_packet(struct arts_msg_header_s *packet);
#ifdef ARTS_DEBUG_INJECTION
/* NULL unless a test sets it before the runtime starts.  Called before the
 * dispatcher acts on a message, and before a message of the grant plane that a
 * rank sends itself runs inline.  True: the message is put aside, whole, and
 * arts_dispatch_let_go(n) hands the n-th one put aside on this rank (from 0)
 * back, to be acted on by the first progress thread at its next pass, outside
 * every other dispatch.  It runs under a lock of the list: it
 * may act on a block's descriptor, and calls nothing that sends, dispatches or
 * waits. */
extern bool (*arts_dispatch_aside_hook)(const struct arts_msg_header_s *packet);
void arts_dispatch_let_go(unsigned int n);
/* Whether the message was put aside: its sender or the dispatcher then does
 * nothing more with it. */
bool arts_dispatch_put_aside(const struct arts_msg_header_s *packet);
/* The progress loop's step: acts on what was let go.  True if anything was. */
bool arts_dispatch_run_let_go(void);
#else
#define arts_dispatch_put_aside(packet) ((void)(packet), false)
#define arts_dispatch_run_let_go() false
#endif
#ifdef __cplusplus
}
#endif

#endif
