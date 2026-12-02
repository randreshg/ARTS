Core Types & Hints (``arts.h``)
===============================

This page documents the supporting types, creation hints, and internal
structures used throughout the ARTS runtime — the definitions in
``arts.h`` that are not part of the function-level groups covered by
:doc:`public_api`, plus the internal structures declared in
``runtime_types.h`` and the coherence module's ``types.h`` headers.

.. contents:: On this page
   :local:
   :depth: 1

Fundamental Types
-----------------

.. doxygengroup:: core_types
   :content-only:
   :members:


Type / Access-Mode Enumeration
------------------------------

.. doxygengroup:: type_enum
   :content-only:
   :members:


Hint Type
---------

.. doxygengroup:: hint_type
   :content-only:
   :members:


Creation Hints
--------------

Three independent hint structs (one each for EDT, DB, and event
creation) so each creation API can grow features that do not apply to
the others.

.. doxygengroup:: hint_structs
   :content-only:
   :members:


Dependency Types
----------------

.. doxygengroup:: dep_types
   :content-only:
   :members:


Event Slot Types
----------------

.. doxygengroup:: event_slots
   :content-only:
   :members:


Event Creation Hint
-------------------

.. doxygengroup:: event_hint
   :content-only:
   :members:


Program entry
-------------

``main_edt``, the program's one entry, which every program defines: the
runtime creates it on rank 0, and everything else starts from EDTs it
creates.

.. doxygengroup:: program_entry
   :content-only:
   :members:


Internal Structures
-------------------

These structures are managed by the runtime internals and are included
here for reference only.

.. doxygengroup:: internal_structs
   :content-only:
   :members:


GUID Layout (``guid.h``)
------------------------

The GUID is a 64-bit integer: the home rank plus one in its top 12 bits, then
an EDT's or an event's key and tag, or a data block's size class and position.
No bit is a kind.  The runtime builds a GUID with ``ARTS_GUID_MAKE_FLAT`` (an
EDT or an event) or ``arts_db_name_make`` (a data block's start), reads its home
rank with ``ARTS_GUID_GET_RANK``, an EDT's or an event's key with
``ARTS_GUID_FLAT_KEY`` and a data block's size class with
``ARTS_GUID_DB_GET_SZHINT``, and reads its kind only through
``arts_guid_get_kind``.  A program decodes a data block's word with the
queries of ``arts.h`` (``arts_db_start``, ``arts_db_offset``, ``arts_db_stride``,
``arts_db_size_bound``, ``arts_db_home``).  See
:doc:`/programming_model/guids` for the bit layout.


Utility
-------

.. doxygenfunction:: arts_printf
