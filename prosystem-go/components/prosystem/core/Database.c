/* ----------------------------------------------------------------------------
 *   ___  ___  ___  ___       ___  ____  ___  _  _
 *  /__/ /__/ /  / /__  /__/ /__    /   /_   / |/ /
 * /    / \  /__/ ___/ ___/ ___/   /   /__  /    /  emulator
 *
 * ----------------------------------------------------------------------------
 * Copyright 2005 Greg Stanton
 * 
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 * ----------------------------------------------------------------------------
 * Database.c
 * ----------------------------------------------------------------------------
 */
#include "Database.h"
#include "Cartridge.h"

void database_Initialize(void) { }

typedef struct cartridge_db
{
   const char *digest;
   const char *title;
   uint8_t type;
   bool pokey;         /* legacy: true = POKEY at $4000 */
   uint8_t controller1;
   uint8_t controller2;
   uint8_t region;
   uint32_t flags;
   int8_t crossx;
   int8_t crossy;
   uint8_t hblank;
   uint16_t pokey_address; /* explicit POKEY address; 0 falls back to pokey bool */
} cartridge_db_t;

static const struct cartridge_db db_list[] = 
{
   {
      "4332c24e4f3bc72e7fe1b77adf66c2b7",         /* digest */
      "3D Asteroids",                             /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "0be996d25144966d5541c9eb4919b289",         /* digest */
      "Ace Of Aces",                              /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      37,                                         /* hblank */
   },
   {
      "aadde920b3aaba03bc10b40bd0619c94",         /* digest */
      "Ace Of Aces",                              /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      37,                                         /* hblank */
   },
   {
      "877dcc97a775ed55081864b2dbf5f1e2",         /* digest */
      "Alien Brigade",                            /* title */
      2,                                          /* type */
      false,                                      /* pokey */
      3,                                          /* controller 1 */
      3,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      15,                                         /* crossx */
      15,                                         /* crossy */
      37                                          /* hblank */
   },
   {
      "de3e9496cb7341f865f27e5a72c7f2f5",         /* digest */
      "Alien Brigade",                            /* title */
      2,                                          /* type */
      false,                                      /* pokey */
      3,                                          /* controller 1 */
      3,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      15,                                         /* crossx */
      -20,                                        /* crossy */
      37                                          /* hblank */
   },
   {
      "404f95103b70975a42cb09946dc3adca",         /* digest */
      "Apple Snaffle (Jul 17-Rev 24) (2009)",     /* title */
      3,                                          /* type */
      true,                                       /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "07342c78619ba6ffcc61c10e907e3b50",         /* digest */
      "Asteroids",                                /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "8fc3a695eaea3984912d98ed4a543376",         /* digest */
      "Ballblazer",                               /* title */
      0,                                          /* type */
      true,                                       /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      28                                          /* hblank */
   },
   {
      "b558814d54904ce0582e2f6a801d03af",         /* digest */
      "Ballblazer",                               /* title */
      0,                                          /* type */
      true,                                       /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      28                                          /* hblank */
   },
   {
      "42682415906c21c6af80e4198403ffda",         /* digest */
      "Barnyard Blaster",                         /* title */
      1,                                          /* type */
      true,                                       /* pokey */
      2,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      10,                                         /* crossy */
      0                                           /* hblank */
   },
   {
      "babe2bc2976688bafb8b23c192658126",         /* digest */
      "Barnyard Blaster",                         /* title */
      1,                                          /* type */
      true,                                       /* pokey */
      2,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      12,                                         /* crossy */
      0                                           /* hblank */
   },
   {
      "f5f6b69c5eb4b55fc163158d1a6b423e",         /* digest */
      "Basketbrawl",                              /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      1,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "fba002089fcfa176454ab507e0eb76cb",         /* digest */
      "Basketbrawl",                              /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      1,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "386bded4a944bae455fedf56206dd1dd",         /* digest */
      "Baseball",                                 /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "aefb78276913e8a166e460222e378fec",         /* digest */
      "Beef Drop",                                /* title */
      0,                                          /* type */
      true,                                       /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "00688131ee74f6c84048c7fa5c71114a",         /* digest */
      "Bentley Bear's Crystal Quest",             /* title */
      2,                                          /* type: SUPERCART_LARGE */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                      /* pokey_address */
   },
   {
      "5a09946e57dbe30408a8f253a28d07db",         /* digest */
      "Centipede",                                /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "38c056a48472d9a9e16ebda5ed91dae7",         /* digest */
      "Centipede",                                /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "93e4387864b014c155d7c17877990d1e",         /* digest */
      "Choplifter",                               /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "59d4edb0230b5acc918b94f6bc94779f",         /* digest */
      "Choplifter",                               /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "2e8e28f6ad8b9b9267d518d880c73ebb",         /* digest */
      "Commando",                                 /* title */
      1,                                          /* type */
      true,                                       /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      8                                           /* hblank */
   },
   {
      "55da6c6c3974d013f517e725aa60f48e",         /* digest */
      "Commando",                                 /* title */
      1,                                          /* type */
      true,                                       /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      8                                           /* hblank */
   },
   {
      "db691469128d9a4217ec7e315930b646",         /* digest */
      "Crack'ed",                                 /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "7cbe78fa06f47ba6516a67a4b003c9ee",         /* digest */
      "Crack'ed",                                 /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "a94e4560b6ad053a1c24e096f1262ebf",         /* digest */
      "Crossbow",                                 /* title */
      2,                                          /* type */
      false,                                      /* pokey */
      3,                                          /* controller 1 */
      3,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      15,                                         /* crossx */
      10,                                         /* crossy */
      0                                           /* hblank */
   },
   {
      "63db371d67a98daec547b2abd5e7aa95",         /* digest */
      "Crossbow",                                 /* title */
      2,                                          /* type */
      false,                                      /* pokey */
      3,                                          /* controller 1 */
      3,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      15,                                         /* crossx */
      5,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "179b76ff729d4849b8f66a502398acae",         /* digest */
      "Dark Chambers",                            /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "a2b8e2f159642c4b91de82e9a2928494",         /* digest */
      "Dark Chambers",                            /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "95ac811c7d27af0032ba090f28c107bd",         /* digest */
      "Desert Falcon",                            /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "2d5d99b993a885b063f9f22ce5e6523d",         /* digest */
      "Desert Falcon",                            /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "731879ea82fc0ca245e39e036fe293e6",         /* digest */
      "Dig Dug",                                  /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "408dca9fc40e2b5d805f403fa0509436",         /* digest */
      "Dig Dug",                                  /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "5e332fbfc1e0fc74223d2e73271ce650",         /* digest */
      "Donkey Kong Jr",                           /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "4dc5f88243250461bd61053b13777060",         /* digest */
      "Donkey Kong Jr",                           /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "19f1ee292a23636bd57d408b62de79c7",         /* digest */
      "Donkey Kong",                              /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "8e96ef14ce9b5d84bcbc996b66d6d4c7",         /* digest */
      "Donkey Kong",                              /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "543484c00ba233736bcaba2da20eeea9",         /* digest */
      "Double Dragon",                            /* title */
      6,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "de2ebafcf0e37aaa9d0e9525a7f4dd62",         /* digest */
      "Double Dragon",                            /* title */
      6,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "cb6f27c7bcbe65b60595d6f54bd39348",         /* digest */
      "Double Dragon (Sprite & Color Hack RC4)",  /* title */
      6,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "59ca19c4b024fdfcd25b75ac836c7749",         /* digest */
      "Double Dragon (Sprite & Color Hack RC7)",  /* title */
      6,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "098b209aac126f2c2edbc982df09cd1b",         /* digest */
      "Double Dragon (Sprite & Color Hack RC7b)", /* title */
      6,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "2251a6a0f3aec84cc0aff66fc9fa91e8",         /* digest */
      "F-18 Hornet",                              /* title */
      5,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "e7709da8e49d3767301947a0a0b9d2e6",         /* digest */
      "F-18 Hornet",                              /* title */
      5,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "d25d5d19188e9f149977c49eb0367cd1",         /* digest */
      "Fatal Run",                                /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "23505651ac2e47f3637152066c3aa62f",         /* digest */
      "Fatal Run",                                /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "07dbbfe612a0a28e283c01545e59f25e",         /* digest */
      "Fight Night",                              /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "e80f24e953563e6b61556737d67d3836",         /* digest */
      "Fight Night",                              /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "cf76b00244105b8e03cdc37677ec1073",         /* digest */
      "Food Fight",                               /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "de0d4f5a9bf1c1bddee3ed2f7ec51209",         /* digest */
      "Food Fight",                               /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "fb8d803b328b2e442548f7799cfa9a4a",         /* digest */
      "Galaga",                                   /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "f5dc7dc8e38072d3d65bd90a660148ce",         /* digest */
      "Galaga",                                   /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "06204dadc975be5e5e37e7cc66f984cf",         /* digest */
      "Gato",                                     /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "fd9e78e201b6baafddfd3e1fbfe6ba31",         /* digest */
      "Hat Trick",                                /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "0baec96787ce17f390e204de1a136e59",         /* digest */
      "Hat Trick",                                /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "c3672482ca93f70eafd9134b936c3feb",         /* digest */
      "Ikari Warriors",                           /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "8c2c2a1ea6e9a928a44c3151ba5c1ce3",         /* digest */
      "Ikari Warriors",                           /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "baebc9246c087e893dfa489632157180",         /* digest */
      "Impossible Mission",                       /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "80dead01ea2db5045f6f4443faa6fce8",         /* digest */
      "Impossible Mission",                       /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "045fd12050b7f2b842d5970f2414e912",         /* digest */
      "Jinks",                                    /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "dfb86f4d06f05ad00cf418f0a59a24f7",         /* digest */
      "Jinks",                                    /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "f18b3b897a25ab3885b43b4bd141b396",         /* digest */
      "Joust",                                    /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "f2dae0264a4b4a73762b9d7177e989f6",         /* digest */
      "Joust",                                    /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "c3a5a8692a423d43d9d28dd5b7d109d9",         /* digest */
      "Karateka",                                 /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "5e0a1e832bbcea6facb832fde23a440a",         /* digest */
      "Karateka",                                 /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "17b3b764d33eae9b5260f01df7bb9d2f",         /* digest */
      "Klax",                                     /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "f57d0af323d4e173fb49ed447f0563d7",         /* digest */
      "Kung Fu Master",                           /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      2,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "2931b75811ad03f3ac9330838f3d231b",         /* digest */
      "Kung Fu Master",                           /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "41b1dfe4174ad5434f1ef1aeeac90592",         /* digest */
      "Kung Fu Master (New Sprites v5)",          /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      2,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "4fc0b16e3a5c463790a04fb42a1e4c40",         /* digest */
      "Kung Fu Master (RC2)",                     /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      2,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "431ca060201ee1f9eb49d44962874049",         /* digest */
      "Mario Bros.",                              /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "d2e861306be78e44248bb71d7475d8a3",         /* digest */
      "Mario Bros.",                              /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "37b5692e33a98115e574185fa8398c22",         /* digest */
      "Mat Mania Challenge",                      /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "6819c37b96063b024898a19dbae2df54",         /* digest */
      "Mat Mania Challenge",                      /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "f2f5e5841e4dda89a2faf8933dc33ea6",         /* digest */
      "Mean 18 Ultimate Golf",                    /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "2e9dbad6c0fa381a6cd1bb9abf98a104",         /* digest */
      "Mean 18 Ultimate Golf",                    /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "bedc30ec43587e0c98fc38c39c1ef9d0",         /* digest */
      "Meltdown",                                 /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      2,                                          /* controller 1 */
      2,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      20,                                         /* crossy */
      0                                           /* hblank */
   },
   {
      "c80155d7eec9e3dcb79aa6b83c9ccd1e",         /* digest */
      "Meltdown",                                 /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      2,                                          /* controller 1 */
      2,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      10,                                         /* crossy */
      0                                           /* hblank */
   },
   {
      "bc1e905db1008493a9632aa83ab4682b",         /* digest */
      "Midnight Mutants",                         /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      20                                          /* hblank */
   },
   {
      "6794ea31570eba0b88a0bf1ead3f3f1b",         /* digest */
      "Midnight Mutants",                         /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      20                                          /* hblank */
   },
   {
      "017066f522908081ec3ee624f5e4a8aa",         /* digest */
      "Missing in Action",                        /* title */
      2,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      3,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "3bc8f554cf86f8132a623cc2201a564b",         /* digest */
      "Motor Psycho",                             /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "5330bfe428a6b601b7e76c2cfc4cd049",         /* digest */
      "Motor Psycho",                             /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "fc0ea52a9fac557251b65ee680d951e5",         /* digest */
      "Ms. Pac-Man",                              /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "56469e8c5ff8983c6cb8dadc64eb0363",         /* digest */
      "Ms. Pac-Man",                              /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "220121f771fc4b98cef97dc040e8d378",         /* digest */
      "Ninja Golf",                               /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "ea0c859aa54fe5eaf4c1f327fab06221",         /* digest */
      "Ninja Golf",                               /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "74569571a208f8b0b1ccfb22d7c914e1",         /* digest */
      "One On One",                               /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      1,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "8dba0425f0262e5704581d8757a1a6e3",         /* digest */
      "One On One",                               /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      1,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "1a5207870dec6fae9111cb747e20d8e3",         /* digest */
      "Pete Rose Baseball",                       /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "ec206c8db4316eb1ebce9fc960da7d8f",         /* digest */
      "Pit Fighter (Overdump)",                   /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "05f43244465943ce819780a71a5b572a",         /* digest */
      "Pit Fighter",                              /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "33aea1e2b6634a1dec8c7006d9afda22",         /* digest */
      "Planet Smashers",                          /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "2837a8fd49b7fc7ccd70fd45b69c5099",         /* digest */
      "Planet Smashers",                          /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "86546808dc60961cdb1b20e761c50ab1",         /* digest */
      "Plutos",                                   /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      50                                          /* hblank */
   },
   {
      "584582bb09ee8122e7fc09dc7d1ed813",         /* digest */
      "Pole Position II",                         /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "865457e0e0f48253b08f77b9e18f93b2",         /* digest */
      "Pole Position II",                         /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "1745feadabb24e7cefc375904c73fa4c",         /* digest */
      "Possible Mission",                         /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "ac03806cef2558fc795a7d5d8dba7bc0",         /* digest */
      "Rampage",                                  /* title */
      6,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "442761655bb25ddfe5f7ab16bf591c6f",         /* digest */
      "Rampart",                                  /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "bfad016d6e77eaccec74c0340aded8b9",         /* digest */
      "Realsports Baseball (Overdump)",           /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "383ed9bd1efb9b6cb3388a777678c928",         /* digest */
      "Realsports Baseball",                      /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "8f7eb10ad0bd75474abf0c6c36c08486",         /* digest */
      "Rescue On Fractalus",                      /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "b3bc889e9cc498636990c5a4d980e85c",         /* digest */
      "Rikki & Vikki",                            /* title */
      7,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "66ecaafe1b82ae68ffc96267aaf7a4d7",         /* digest */
      "Robotron",                                 /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "980c35ae9625773a450aa7ef51751c04",         /* digest */
      "Scrapyard Dog",                            /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "53db322c201323fe2ca8f074c0a2bf86",         /* digest */
      "Scrapyard Dog",                            /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "b697d9c2d1b9f6cb21041286d1bbfa7f",         /* digest */
      "Sentinel",                                 /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      2,                                          /* controller 1 */
      2,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      13,                                         /* crossx */
      -13,                                        /* crossy */
      0                                           /* hblank */
   },
   {
      "5469b4de0608f23a5c4f98f331c9e75f",         /* digest */
      "Sentinel",                                 /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      2,                                          /* controller 1 */
      2,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      20,                                         /* crossx */
      25,                                         /* crossy */
      0                                           /* hblank */
   },
   {
      "2d643ac548c40e58c99d0fe433ba4ba0",         /* digest */
      "Sirius",                                   /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      2,                                          /* controller 1 */
      2,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "cbb0746192540a13b4c7775c7ce2021f",         /* digest */
      "Summer Games",                             /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "cc18e3b37a507c4217eb6cb1de8c8538",         /* digest */
      "Super Huey UH-IX",                         /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "162f9c953f0657689cc74ab20b40280f",         /* digest */
      "Super Huey UH-IX",                         /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "59b5793bece1c80f77b55d60fb39cb94",         /* digest */
      "Super Skatebordin'",                       /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "95d7c321dce8f57623a9c5b4947bb375",         /* digest */
      "Super Skatebordin'",                       /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "44f862bca77d68b56b32534eda5c198d",         /* digest */
      "Tank Command (Overdump)",                  /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "5c4f752371a523f15e9980fea73b874d",         /* digest */
      "Tank Command",                             /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "5d9ac066e685432825d968f166b042ec",         /* digest */
      "Tiger-Heli",                               /* title */
      2,                                          /* type: SUPERCART_LARGE */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                      /* pokey_address */
   },
   {
      "1af475ff6429a160752b592f0f92b287",         /* digest */
      "Title Match Pro Wrestling",                /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "3bb9c8d9adc912dd7f8471c97445cd8d",         /* digest */
      "Title Match Pro Wrestling",                /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "c3903ab01a51222a52197dbfe6538ecf",         /* digest */
      "Tomcat F-14 Simulator",                    /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "682338364243b023ecc9d24f0abfc9a7",         /* digest */
      "Tomcat F-14 Simulator",                    /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "208ef955fa90a29815eb097bce89bace",         /* digest */
      "Touchdown Football",                       /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "d12e665347f354048b9d13092f7868c9",         /* digest */
      "Tower Toppler (Overdump)",                 /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "8d64763db3100aadc552db5e6868506a",         /* digest */
      "Tower Toppler",                            /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "32a37244a9c6cc928dcdf02b45365aa8",         /* digest */
      "Tower Toppler",                            /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "acf63758ecf3f3dd03e9d654ae6b69b7",         /* digest */
      "Water Ski (Overdump)",                     /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "427cb05d0a1abb068998e2760d77f4fb",         /* digest */
      "Water Ski",                                /* title */
      1,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "3799d72f78dda2ee87b0ef8bf7b91186",         /* digest */
      "Winter Games",                             /* title */
      3,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "05fb699db9eef564e2fe45c568746dbc",         /* digest */
      "Xenophobe",                                /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "70937c3184f0be33d06f7f4382ca54de",         /* digest */
      "Xenophobe",                                /* title */
      4,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "d7dc17379aa25e5ae3c14b9e780c6f6d",         /* digest */
      "Xevious",                                  /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "b1a9f196ce5f47ca8caf8fa7bc4ca46c",         /* digest */
      "Xevious",                                  /* title */
      0,                                          /* type */
      false,                                      /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0                                           /* hblank */
   },
   {
      "0fec9c1f5973c7a1dc55318ec97d8d17",         /* digest */
      "1942 (Extended) (World) (Aftermarket) (Unl)",
      2,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "0430094ad660d9900a8489c936fa2f20",         /* digest */
      "1942 (Small) (World) (Aftermarket) (Unl)",
      4,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "fd9353d42cca5f81fe7af866592b94c3",         /* digest */
      "1942 (World) (Aftermarket) (Unl)",
      2,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "6f157f421c7ed5d952b393122d37915e",         /* digest */
      "2048 (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "10ff87ebfeec99858cc80293b0c1686e",         /* digest */
      "Alpha Race (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "e1da4c3ea0d26ae0a893741b49be2274",         /* digest */
      "Arkanoid (World) (Demo) (Aftermarket) (Unl)",
      4,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "eea04359df6770d66b0d97c2cea1932f",         /* digest */
      "Armor Attack II (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "a65f79ad4a0bbdecd59d5f7eb3623fd7",         /* digest */
      "Asteroids Deluxe (World) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "1baf41de200f26ec643625021290bec2",         /* digest */
      "Asteroids Deluxe (World) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "55ffe535897c368be7a80d582f6a68cb",         /* digest */
      "Astro Blaster (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "b4be9c25ea078608310f0ddc409e7cc1",         /* digest */
      "Astro Fighter (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "a6c02ae92d6937cb885f6909c0a8a2e1",         /* digest */
      "Atlas (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      0,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "a1a0f95e7cf484db26df3cbd8a5415c4",         /* digest */
      "Attack of the PETSCII Robots (World) (Demo) (Aftermarket) (Unl)",
      2,                                          /* type */
      false,                                     /* pokey */
      11,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0800                                          /* pokey_address */
   },
   {
      "7cdfbe37634e7dcd4dc67db7edbcd3ba",         /* digest */
      "Baby Pac-Man (World) (2019-02-09) (Beta) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "2b31dfab41dce110dd136fd06606e1ca",         /* digest */
      "Baby Pac-Man (World) (Digital) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "34483432b92f565f4ced82a141119164",         /* digest */
      "Bentley Bear's Crystal Quest (World) (NTSC) (Aftermarket) (Unl)",
      2,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "4307a86b0d23d171c3b40bcdbe7638fd",         /* digest */
      "bonQ (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "4a8a22cff154f479f1ddaa386f21fc39",         /* digest */
      "Boom! (World) (Demo) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "825c03c049306c16bd654d9d0e344cf3",         /* digest */
      "Cartesian Chaos (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "299d31c8e181fdd011df2014451bdf0f",         /* digest */
      "Crazy Bricks (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "0c2f248a1ae9bfd14b1bcc1bd9f3a41e",         /* digest */
      "Danger Zone (World) (2020-12-31) (Demo) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "fab7b59dd580dce0b28be3e74a7b8433",         /* digest */
      "DeathMerchant (World) (v1.30) (Digital) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "1b1a9d0676af86bc92dd0c5cef1e1877",         /* digest */
      "Destroyer 7800 (World) (v1.03) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "c3107d3e3e17d67e3a11d47a5946a4f3",         /* digest */
      "Donkey Kong XM (World) (Demo) (NTSC) (Aftermarket) (Unl)",
      2,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "8caa29a8d9214ca02697b3357102309a",         /* digest */
      "Donkey Kong XM (World) (Demo) (PAL) (Aftermarket) (Unl)",
      2,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "e3cdb632ffce5ec97c3e889578aca437",         /* digest */
      "Dragon's Cache (World) (2020-10-24) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "9bcba331599c03e6b91e69c6874768f8",         /* digest */
      "Dragon's Cache (World) (2020-10-24) (BupSystem) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "7b7825ca2c79148f1c4ade6baacc1a76",         /* digest */
      "Dragon's Cache (World) (2021-02-07) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "77164df89ae49b4dd72906a21e787233",         /* digest */
      "Dragon's Descent (World) (2021-07-31) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "8c2798f929a43317f300d3ccbe25918e",         /* digest */
      "Dragon's Havoc (World) (2022-12-31) (Demo) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "e36725e9e8f3963a17e521a89dea1a85",         /* digest */
      "Drelbs (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "b3143adbbb7d7d189e918e5b29d55a72",         /* digest */
      "Dungeon Stalker (World) (1.245d) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "454f3abc266e8fe4554cc729f530d650",         /* digest */
      "Easter Klondike Solitaire (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      0,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "6287727ab36391a62f728bbdee88675c",         /* digest */
      "FailSafe (World) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "84c4b4ed75f41417ac7cbceac71e3856",         /* digest */
      "FailSafe (World) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "e7d89669a7f92ec2cc99d9663a28671c",         /* digest */
      "Frenzy (World) (v1.06) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "26031dea7251fb861cb55f86742c9d6e",         /* digest */
      "Frenzy (World) (v1.07) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "6053233cb59c0b4ca633623fd76c4576",         /* digest */
      "Froggie (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "0c097bc8c786af182935081ac5cd631f",         /* digest */
      "Galaxian (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "e443f7fb5be3283dd44c0f5d80c3a7b3",         /* digest */
      "GoSub (World) (Digital) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "ac7444b4f6cffc9c78a4bdf383f21b63",         /* digest */
      "Harpy's Curse (World) (2023-09-17) (Proto) (Aftermarket) (Unl)",
      4,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "64717953882a4aebe463f453ca00b9be",         /* digest */
      "Jacks or Better Poker (World) (v1.37) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "bde3abe40d302d8c4c65c9690c05dbc4",         /* digest */
      "Jr. Pac-Man (World) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "e274e7285bb8f97d4d9acddc8497ed9e",         /* digest */
      "Jr. Pac-Man (World) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "a9211b4fe543aac629ecb7eb0816c4f5",         /* digest */
      "Jr. Pac-Man (World) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "927edf157f88b8f5863254d9a65f05a8",         /* digest */
      "K.C. Munchkin (World) (v1.00) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "aa0b9560d6610378bda58f09f265d6ad",         /* digest */
      "K.C. Munchkin (World) (v1.01) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "1c9deabc48f07d1bf2c68731fccd27b5",         /* digest */
      "Keystone Koppers (World) (2022-12-22) (Demo) (Aftermarket) (Unl)",
      4,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "8151cd4d4bce851b553e0eae51d94f0c",         /* digest */
      "Keystone Koppers (World) (Aftermarket) (Unl)",
      4,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "33dbb58f9ee73e9f476b4ebbc8190c88",         /* digest */
      "Knight Guy in Low-Res World - Castle Days (World) (RC1.1) (Aftermarket) (Unl)",
      2,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "8385daccee02ccda081eed45eba1479d",         /* digest */
      "Legend of Silverpeak (World) (v1.00) (Aftermarket) (Unl)",
      2,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "271864e0978278a3e2fb04273db69d57",         /* digest */
      "Legend of Silverpeak (World) (v1.01) (Aftermarket) (Unl)",
      2,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "c3f6201d6a9388e860328c963a3301cc",         /* digest */
      "Meteor Shower (World) (v1.05) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "dc0bf52475030c05671dd187e9a99f08",         /* digest */
      "Meteor Shower (World) (v1.05) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "a44241d782ee14b53483487cc8216274",         /* digest */
      "Meteor Shower (World) (v1.06) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "198b2f269ddff80aaff066b9318b09e6",         /* digest */
      "Meteor Shower (World) (v1.06) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "3a15fe7bead3d9b90f3fb13d63e1ee42",         /* digest */
      "Moon Cresta (World) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "3c05784f55167a10028225d20b38fef5",         /* digest */
      "Moon Cresta (World) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "35433868dfe383ae21fd77507e5a478d",         /* digest */
      "Ms. Pac-Man 320 (World) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "bc56f803d65658f92c17e6c2b271a507",         /* digest */
      "Ms. Pac-Man 320 (World) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "3d9c52142f9e53f516d3408daad376f3",         /* digest */
      "Oozy the Goo Gaiden (World) (Aftermarket) (Unl)",
      2,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "89678ebc7d4605e86cffd2a1ec7cc7b9",         /* digest */
      "Orion Assault (World) (v01.78b) (Proto) (Aftermarket) (Unl)",
      4,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "2b51ebf2f371d0790a5629e27727ebba",         /* digest */
      "Pac-Man - Energy Drink Edition (World) (v1.02) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "60982f430b762343d53e48f70acfa6d0",         /* digest */
      "Pac-Man 320 (World) (v1.05) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "180121ecb4aabc7daa945b355e15c254",         /* digest */
      "Pac-Man 320 (World) (v1.05) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "39dc7f6f39f9b3e341a5ffea76e71fb1",         /* digest */
      "Pac-Man Collection - 40th Anniversary Edition (World) (Digital) (Aftermarket) (Unl)",
      1,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "200ef9c7b36afd3b1b6ce32065a259bb",         /* digest */
      "Pac-Man Collection - Remastered Edition (World) (NTSC) (TIA) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "fddb22207cf6159f91ba31edcb8c5ce5",         /* digest */
      "Pac-Man Collection - Remastered Edition (World) (PAL) (TIA) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "6a432fd1e9d42a294bdb04d2c3d1e17f",         /* digest */
      "Pac-Man Collection - Ultimate Edition (World) (NTSC) (Pokey) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "41c6dcd63db9c90795903c362a09c5d8",         /* digest */
      "Pac-Man Collection - Ultimate Edition (World) (PAL) (Pokey) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "290dbb0fa08f4750a5934bbdc27dc5bc",         /* digest */
      "Pac-Man Collection (World) (Digital) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "d622c9de8a823ba1c079510cef6ed817",         /* digest */
      "Pac-Man Collection (World) (Digital) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "d0bf3b841ad4bbd356e9588874749a13",         /* digest */
      "Pac-Man Plus 320 (World) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "1482beef7dbdb122f6bb4b03640888f2",         /* digest */
      "Pac-Man Plus 320 (World) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "a6b91a759b34f6c61462195fc783b6db",         /* digest */
      "Pirate Cove (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      0,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "851f901cbc78824f6754f362c00ae648",         /* digest */
      "Plink (World) (Aftermarket) (Unl)",
      4,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "74f0283c566bdee8543e4fdc5cb8b201",         /* digest */
      "Plutos XM (World) (Aftermarket) (Unl)",
      1,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "f0abd58c1de2ba3e577f90c3d52dd7fc",         /* digest */
      "Poetiru (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "61e6a16889b62216116eea136269a4c0",         /* digest */
      "Popeye (World) (v2.40) (Demo) (Aftermarket) (Unl)",
      2,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "43525a0405184875c2ecfd0196886a34",         /* digest */
      "Rip-Off (World) (v1.05) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "106b409c6f4c219b1a3b3d099ead3b2b",         /* digest */
      "Rip-Off (World) (v1.05) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "803743fe18600f292456539906464421",         /* digest */
      "Rip-Off (World) (v1.06) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "7389b31c8bb7442c708416d818d8d19a",         /* digest */
      "Rip-Off (World) (v1.06) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "9646d482a8ad187ae52cd21c0de365fb",         /* digest */
      "Robot Finds Kitten (World) (2005-06-19) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      0,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "e4c2179b37693b84aa9c8d85f2527004",         /* digest */
      "Robot Finds Kitten (World) (2022-03-31) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      0,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "20da5baeb57e1bd3ed313a7b18074efb",         /* digest */
      "Santa Simon (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "57651b6c8e62811fab0361cea537b79c",         /* digest */
      "Scramble (World) (v1.14) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "65fe82f419f6583a0f9a736242cb303d",         /* digest */
      "Scramble (World) (v1.14) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "31b20a4710e691300bb4aa62cf02284c",         /* digest */
      "Scramble (World) (v1.15) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "d79a44f51f21fc5bfe4448453d402d30",         /* digest */
      "Scramble (World) (v1.15) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "9bd70c06d3386f76f8162881699a777a",         /* digest */
      "Serpentine (World) (Aftermarket) (Unl)",
      4,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0x0450                                          /* pokey_address */
   },
   {
      "19586366f625db75b145f62c1d668f8e",         /* digest */
      "Shoot the UFO 2015 (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "16069c1f1416a84c0e7d9325885dd9bc",         /* digest */
      "Shuriken (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      0,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "96f69b85e0b43bbebbbd59bb8276a372",         /* digest */
      "Sick Pickles (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "c044ac97a06a537b68ec116363147086",         /* digest */
      "Sirius XM (World) (Aftermarket) (Unl)",
      1,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "280c599bef1abbd9f70c1e26696ef242",         /* digest */
      "Slide Boy in Maze Land (World) (2021-05-10) (Beta) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "f415904c5b48c294e627ab7dbf697830",         /* digest */
      "Slide Boy in Maze Land (World) (Digital) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "771cb4609347657f63e6f0eb26036e35",         /* digest */
      "Space Duel (World) (v1.09) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "a84c1b2300fbfbf21b1c02387f613dad",         /* digest */
      "Space Duel (World) (v1.09) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "6adf79558a3d7f5beca1bb8d34337417",         /* digest */
      "Space Invaders (World) (v2.01) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "57c5026c60e939c285c44e6fa1bfbc81",         /* digest */
      "Space Invaders (World) (v2.01) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "783d09ad9542b0bb28aa4cc6ffcf8aa6",         /* digest */
      "Space Invaders (World) (v2.02) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "9a11430d4eaeb3f7375bc2b92353c5db",         /* digest */
      "Space Race (World) (v0.96) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "32b920423d0e131acfd745c0e5e43e67",         /* digest */
      "Stinger (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      0,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "81cee326b99d6831de10a566e338bd25",         /* digest */
      "Super Circus AtariAge (World) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "f4ad1a1d732c2c8cdbd21dabaf38a46c",         /* digest */
      "Super Circus AtariAge (World) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "2d6c9658cf770a396a106195f81fcc21",         /* digest */
      "Super Circus AtariAge (World) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      true,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "7ab539bb0e99e1e5a1c89230bde64610",         /* digest */
      "Super Pac-Man (World) (v1.09) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "61aa4a074ad08c524fbee88d15e369ea",         /* digest */
      "Super Pac-Man (World) (v1.09) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "88b9de0eba37ba516590fa8b860155f0",         /* digest */
      "Super Pac-Man (World) (v1.10) (NTSC) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "ca9a7b264b334a15e3b1c7411758ade7",         /* digest */
      "Super Pac-Man (World) (v1.10) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "28aa5db1ae42578e4dad83eb0b78c472",         /* digest */
      "Super Pac-Man (World) (v1.10) (PAL) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      1,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "ff825fcbed9bf6993edd422fcc592673",         /* digest */
      "Touchdown Challenge (World) (v2.21) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "0d7e2674d802b41286e667bbae3bcc94",         /* digest */
      "Tunnels of Hyperion (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "79df20ee86a989e669158bcb9d113e8a",         /* digest */
      "UniWarS (World) (v1.05) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "f982c7dbf74c9c049cf7f875a46ed818",         /* digest */
      "UniWarS (World) (v1.06) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "412cc5bfa08bd03244b9c4e8d46cd0a0",         /* digest */
      "Wasp! (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      0,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "846751861993b907c512cc9c10c67035",         /* digest */
      "Wizard's Dungeon (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "71ce8910b0efd5d0014a9695cce3b7ad",         /* digest */
      "Wordle (World) (v1.07) (Aftermarket) (Unl)",
      1,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      1,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
   {
      "6813ffff510f930c867b3f0aba78ac85",         /* digest */
      "Worm! (World) (Aftermarket) (Unl)",
      0,                                          /* type */
      false,                                     /* pokey */
      1,                                          /* controller 1 */
      0,                                          /* controller 2 */
      0,                                          /* region */
      0,                                          /* flags */
      0,                                          /* crossx */
      0,                                          /* crossy */
      0,                                          /* hblank */
      0                                          /* pokey_address */
   },
};

void database_Load(const char *digest)
{
   unsigned i;
   size_t len = sizeof(db_list) / sizeof(db_list[0]);

   for (i = 0; i < len; i++)
   {
      if (!strcmp(db_list[i].digest, digest))
      {
         cartridge_type          = db_list[i].type;
         if(db_list[i].pokey_address)
            cartridge_pokey_address = db_list[i].pokey_address;
         else
            cartridge_pokey_address = db_list[i].pokey ? 0x4000 : 0;
         cartridge_controller[0] = db_list[i].controller1;
         cartridge_controller[1] = db_list[i].controller2;
         cartridge_region        = db_list[i].region;
         cartridge_flags         = db_list[i].flags;
         return;
      }
   }
}
