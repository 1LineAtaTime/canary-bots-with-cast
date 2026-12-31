-- Items a weekly delivery task can ask for, with the lowest and the highest amount of the official game.
-- Items without a definition in items.xml are left out; add them here once they have one.
return function(api)
	api.config.weeklyItems = {
		{ id = 811, min = 10, max = 20 }, -- terra mantle
		{ id = 813, min = 100, max = 200 }, -- terra boots
		{ id = 818, min = 25, max = 50 }, -- magma boots
		{ id = 819, min = 25, max = 50 }, -- glacier shoes
		{ id = 820, min = 10, max = 20 }, -- lightning boots
		{ id = 824, min = 10, max = 20 }, -- glacier robe
		{ id = 825, min = 10, max = 20 }, -- lightning robe
		{ id = 826, min = 25, max = 50 }, -- magma coat
		{ id = 827, min = 10, max = 20 }, -- magma monocle
		{ id = 828, min = 25, max = 50 }, -- lightning headband
		{ id = 829, min = 50, max = 100 }, -- glacier mask
		{ id = 830, min = 100, max = 200 }, -- terra hood
		{ id = 3234, min = 10, max = 20 }, -- cookbook
		{ id = 3269, min = 50, max = 100 }, -- halberd
		{ id = 3275, min = 25, max = 50 }, -- double axe
		{ id = 3291, min = 50, max = 100 }, -- knife
		{ id = 3292, min = 10, max = 20 }, -- combat knife
		{ id = 3301, min = 10, max = 20 }, -- broadsword
		{ id = 3306, min = 50, max = 100 }, -- golden sickle
		{ id = 3307, min = 25, max = 50 }, -- scimitar
		{ id = 3316, min = 25, max = 50 }, -- orcish axe
		{ id = 3318, min = 25, max = 50 }, -- knight axe
		{ id = 3320, min = 10, max = 20 }, -- fire axe
		{ id = 3322, min = 10, max = 20 }, -- dragon hammer
		{ id = 3330, min = 10, max = 20 }, -- heavy machete
		{ id = 3333, min = 10, max = 20 }, -- crystal mace
		{ id = 3337, min = 25, max = 50 }, -- bone club
		{ id = 3342, min = 10, max = 20 }, -- war axe
		{ id = 3346, min = 10, max = 20 }, -- ripper lance
		{ id = 3364, min = 5, max = 10 }, -- golden legs
		{ id = 3371, min = 25, max = 50 }, -- knight legs
		{ id = 3373, min = 10, max = 20 }, -- strange helmet
		{ id = 3413, min = 25, max = 50 }, -- battle shield
		{ id = 3415, min = 50, max = 100 }, -- guardian shield
		{ id = 3421, min = 25, max = 50 }, -- dark shield
		{ id = 3429, min = 10, max = 20 }, -- black shield
		{ id = 3557, min = 100, max = 200 }, -- plate legs
		{ id = 3575, min = 10, max = 20 }, -- wood cape
		{ id = 5479, min = 10, max = 20 }, -- cat's paw
		{ id = 5800, min = 50, max = 100 }, -- grappling hook
		{ id = 5888, min = 10, max = 20 }, -- piece of hell steel
		{ id = 5889, min = 10, max = 20 }, -- piece of draconian steel
		{ id = 6558, min = 250, max = 500 }, -- flask of demonic blood
		{ id = 7381, min = 10, max = 20 }, -- mammoth whopper
		{ id = 7383, min = 10, max = 20 }, -- relic sword
		{ id = 7386, min = 10, max = 20 }, -- mercenary sword
		{ id = 7387, min = 50, max = 100 }, -- diamond sceptre
		{ id = 7388, min = 10, max = 20 }, -- vile axe
		{ id = 7402, min = 10, max = 20 }, -- dragon slayer
		{ id = 7413, min = 25, max = 50 }, -- titan axe
		{ id = 7425, min = 10, max = 20 }, -- taurus mace
		{ id = 7427, min = 10, max = 20 }, -- chaos mace
		{ id = 7428, min = 10, max = 20 }, -- bonebreaker
		{ id = 7436, min = 10, max = 20 }, -- angelic axe
		{ id = 7449, min = 25, max = 50 }, -- crystal sword
		{ id = 7454, min = 25, max = 50 }, -- glorious axe
		{ id = 8043, min = 10, max = 20 }, -- focus cape
		{ id = 8045, min = 10, max = 20 }, -- hibiscus dress
		{ id = 8050, min = 10, max = 20 }, -- crystalline armor
		{ id = 8061, min = 10, max = 20 }, -- skullcracker armor
		{ id = 8074, min = 10, max = 20 }, -- spellbook of mind control
		{ id = 9054, min = 50, max = 100 }, -- glob of acid slime
		{ id = 9055, min = 50, max = 100 }, -- glob of tar
		{ id = 9631, min = 50, max = 100 }, -- scarab pincers
		{ id = 9632, min = 100, max = 200 }, -- ancient stone
		{ id = 9637, min = 100, max = 200 }, -- hellhound slobber
		{ id = 9643, min = 100, max = 200 }, -- thorn
		{ id = 9649, min = 50, max = 100 }, -- gauze bandage
		{ id = 9652, min = 50, max = 100 }, -- witch broom
		{ id = 9656, min = 10, max = 20 }, -- broken gladiator shield
		{ id = 9659, min = 25, max = 50 }, -- half-eaten brain
		{ id = 9662, min = 25, max = 50 }, -- mutated bat ear
		{ id = 9667, min = 50, max = 50 }, -- boggy dreads
		{ id = 9668, min = 25, max = 50 }, -- mutated rat tail
		{ id = 9688, min = 100, max = 200 }, -- bundle of cursed straw
		{ id = 10276, min = 50, max = 100 }, -- elder bonelord tentacle
		{ id = 10277, min = 25, max = 50 }, -- bony tail
		{ id = 10278, min = 50, max = 100 }, -- stone wing
		{ id = 10282, min = 25, max = 50 }, -- hydra head
		{ id = 10291, min = 100, max = 200 }, -- rotten piece of cloth
		{ id = 10293, min = 100, max = 200 }, -- striped fur
		{ id = 10301, min = 25, max = 50 }, -- centipede leg
		{ id = 10303, min = 25, max = 50 }, -- dark rosary
		{ id = 10305, min = 250, max = 500 }, -- lump of earth
		{ id = 10306, min = 268, max = 402 }, -- essence of a bad dream
		{ id = 10308, min = 50, max = 100 }, -- mutated flesh
		{ id = 10310, min = 50, max = 100 }, -- shiny stone
		{ id = 10312, min = 25, max = 50 }, -- scythe leg
		{ id = 10313, min = 10, max = 20 }, -- winged tail
		{ id = 10315, min = 50, max = 100 }, -- sulphurous stone
		{ id = 10316, min = 266, max = 408 }, -- unholy bone
		{ id = 10317, min = 50, max = 100 }, -- werewolf fur
		{ id = 10320, min = 50, max = 100 }, -- book of necromantic rituals
		{ id = 10321, min = 50, max = 100 }, -- mammoth tusk
		{ id = 10384, min = 10, max = 20 }, -- zaoan armor
		{ id = 10386, min = 10, max = 20 }, -- zaoan shoes
		{ id = 10397, min = 50, max = 100 }, -- weaver's wandtip
		{ id = 10404, min = 50, max = 100 }, -- bone shoulderplate
		{ id = 10407, min = 50, max = 100 }, -- shaggy tail
		{ id = 10408, min = 25, max = 50 }, -- spiked iron ball
		{ id = 10410, min = 25, max = 50 }, -- cursed shoulder spikes
		{ id = 10411, min = 50, max = 100 }, -- widow's mandibles
		{ id = 10413, min = 25, max = 50 }, -- zaogun flag
		{ id = 10414, min = 50, max = 100 }, -- zaogun shoulderplates
		{ id = 10415, min = 25, max = 50 }, -- high guard flag
		{ id = 10416, min = 50, max = 100 }, -- high guard shoulderplates
		{ id = 10418, min = 50, max = 100 }, -- broken halberd
		{ id = 10438, min = 10, max = 20 }, -- spellweaver's robe
		{ id = 10439, min = 10, max = 20 }, -- zaoan robe
		{ id = 10444, min = 25, max = 50 }, -- dragon priest's wandtip
		{ id = 10449, min = 25, max = 50 }, -- ghastly dragon head
		{ id = 10454, min = 50, max = 100 }, -- terramite legs
		{ id = 10455, min = 50, max = 100 }, -- lancer beetle shell
		{ id = 10456, min = 10, max = 20 }, -- sandcrawler shell
		{ id = 11443, min = 25, max = 50 }, -- girlish hair decoration
		{ id = 11449, min = 10, max = 20 }, -- blood preservation
		{ id = 11450, min = 10, max = 20 }, -- small notebook
		{ id = 11454, min = 10, max = 20 }, -- luminous orb
		{ id = 11456, min = 25, max = 50 }, -- dirty turban
		{ id = 11457, min = 50, max = 100 }, -- dragon's tail
		{ id = 11465, min = 304, max = 471 }, -- elven astral observer
		{ id = 11471, min = 100, max = 200 }, -- kongra's shoulderpad
		{ id = 11477, min = 50, max = 100 }, -- orcish gear
		{ id = 11482, min = 10, max = 20 }, -- piece of warrior armor
		{ id = 11487, min = 100, max = 200 }, -- quara tentacle
		{ id = 11488, min = 100, max = 200 }, -- quara eye
		{ id = 11490, min = 100, max = 200 }, -- quara pincers
		{ id = 11491, min = 25, max = 50 }, -- quara bone
		{ id = 11510, min = 25, max = 50 }, -- scroll of heroic deeds
		{ id = 11511, min = 10, max = 20 }, -- banana sash
		{ id = 11512, min = 25, max = 50 }, -- small flask of eyedrops
		{ id = 11514, min = 10, max = 20 }, -- colourful feather
		{ id = 11659, min = 50, max = 100 }, -- draken wristbands
		{ id = 11660, min = 50, max = 100 }, -- broken draken mail
		{ id = 11661, min = 100, max = 200 }, -- broken slicer
		{ id = 11671, min = 50, max = 100 }, -- eye of corruption
		{ id = 11672, min = 25, max = 50 }, -- tail of corruption
		{ id = 11673, min = 25, max = 50 }, -- scale of corruption
		{ id = 12313, min = 25, max = 50 }, -- stampor talons
		{ id = 12683, min = 10, max = 20 }, -- heavy trident
		{ id = 12730, min = 100, max = 200 }, -- eye of a deepling
		{ id = 14008, min = 50, max = 100 }, -- spellsinger's seal
		{ id = 14009, min = 25, max = 50 }, -- key to the drowned library
		{ id = 14010, min = 25, max = 50 }, -- deepling guard belt buckle
		{ id = 14011, min = 50, max = 100 }, -- deepling breaktime snack
		{ id = 14013, min = 100, max = 200 }, -- deeptags
		{ id = 14017, min = 25, max = 50 }, -- deepling scales
		{ id = 14041, min = 100, max = 200 }, -- deepling ridge
		{ id = 14044, min = 25, max = 50 }, -- deepling claw
		{ id = 14076, min = 50, max = 100 }, -- swarmer antenna
		{ id = 14078, min = 50, max = 100 }, -- spitter nose
		{ id = 14080, min = 25, max = 50 }, -- waspoid claw
		{ id = 14083, min = 50, max = 100 }, -- compound eye
		{ id = 14225, min = 50, max = 100 }, -- dung ball
		{ id = 14247, min = 10, max = 20 }, -- ornate crossbow
		{ id = 16130, min = 100, max = 200 }, -- magma clump
		{ id = 16132, min = 25, max = 50 }, -- eye of a weeper
		{ id = 16133, min = 50, max = 100 }, -- pulverized ore
		{ id = 16135, min = 250, max = 500 }, -- vein of ore
		{ id = 16138, min = 100, max = 200 }, -- crystalline spikes
		{ id = 16139, min = 25, max = 50 }, -- humongous chunk
		{ id = 16140, min = 25, max = 50 }, -- hideous chunk
		{ id = 16160, min = 10, max = 20 }, -- crystalline sword
		{ id = 16163, min = 10, max = 20 }, -- crystal crossbow
		{ id = 17463, min = 50, max = 100 }, -- damselfly eye
		{ id = 17809, min = 50, max = 100 }, -- bola
		{ id = 17812, min = 25, max = 50 }, -- ratana
		{ id = 17817, min = 50, max = 100 }, -- cheese cutter
		{ id = 17818, min = 50, max = 100 }, -- cheesy figurine
		{ id = 17819, min = 50, max = 100 }, -- earflap
		{ id = 17824, min = 25, max = 50 }, -- swampling club
		{ id = 17826, min = 25, max = 50 }, -- lost basher's spike
		{ id = 17829, min = 10, max = 20 }, -- buckle
		{ id = 17830, min = 25, max = 50 }, -- bonecarving knife
		{ id = 17831, min = 50, max = 100 }, -- bone fetish
		{ id = 17847, min = 50, max = 100 }, -- wimp tooth chain
		{ id = 17850, min = 100, max = 200 }, -- holy ash
		{ id = 17851, min = 25, max = 50 }, -- broken throwing axe
		{ id = 17853, min = 25, max = 50 }, -- lost bracers
		{ id = 17854, min = 50, max = 100 }, -- mad froth
		{ id = 17855, min = 50, max = 100 }, -- red hair dye
		{ id = 17856, min = 50, max = 100 }, -- basalt fetish
		{ id = 17857, min = 50, max = 100 }, -- basalt figurine
		{ id = 17859, min = 10, max = 20 }, -- spiky club
		{ id = 18924, min = 10, max = 20 }, -- tooth file
		{ id = 18925, min = 25, max = 50 }, -- lancet
		{ id = 18926, min = 25, max = 50 }, -- horoscope
		{ id = 18927, min = 25, max = 50 }, -- vampire's cape chain
		{ id = 18928, min = 25, max = 50 }, -- blood tincture in a vial
		{ id = 18995, min = 50, max = 100 }, -- venison
		{ id = 19110, min = 50, max = 100 }, -- dowser
		{ id = 19111, min = 50, max = 100 }, -- fir cone
		{ id = 20198, min = 100, max = 100 }, -- frazzle tongue
		{ id = 20201, min = 50, max = 100 }, -- silencer resonating chamber
		{ id = 20202, min = 50, max = 100 }, -- dead weight
		{ id = 20203, min = 100, max = 200 }, -- trapped bad dream monster
		{ id = 20204, min = 50, max = 100 }, -- bowl of terror sweat
		{ id = 20206, min = 50, max = 100 }, -- hemp rope
		{ id = 20207, min = 50, max = 100 }, -- pool of chitinous glue
		{ id = 21103, min = 100, max = 200 }, -- glooth injection tube
		{ id = 21164, min = 10, max = 20 }, -- glooth cape
		{ id = 21165, min = 10, max = 20 }, -- rubber cap
		{ id = 21168, min = 10, max = 20 }, -- alloy legs
		{ id = 21169, min = 10, max = 20 }, -- metal spats
		{ id = 21171, min = 10, max = 20 }, -- metal bat
		{ id = 21174, min = 10, max = 20 }, -- mino lance
		{ id = 21175, min = 100, max = 200 }, -- mino shield
		{ id = 21178, min = 10, max = 20 }, -- glooth club
		{ id = 21179, min = 10, max = 20 }, -- glooth blade
		{ id = 21180, min = 10, max = 20 }, -- glooth axe
		{ id = 21182, min = 50, max = 100 }, -- glob of glooth
		{ id = 21193, min = 50, max = 100 }, -- metal jaw
		{ id = 21195, min = 100, max = 200 }, -- poisoned fang
		{ id = 21196, min = 100, max = 200 }, -- necromantic rust
		{ id = 21197, min = 100, max = 200 }, -- slimy leaf tentacle
		{ id = 21199, min = 25, max = 50 }, -- giant pacifier
		{ id = 21201, min = 25, max = 50 }, -- execowtioner mask
		{ id = 21204, min = 50, max = 100 }, -- cowbell
		{ id = 21974, min = 50, max = 100 }, -- golden lotus brooch
		{ id = 22051, min = 100, max = 200 }, -- werebadger claws
		{ id = 22054, min = 100, max = 200 }, -- wereboar tusks
		{ id = 22055, min = 100, max = 200 }, -- werebadger skull
		{ id = 22056, min = 100, max = 200 }, -- werebear skull
		{ id = 22057, min = 100, max = 200 }, -- werebear fur
		{ id = 22085, min = 10, max = 20 }, -- fur armor
		{ id = 22086, min = 10, max = 20 }, -- badger boots
		{ id = 22087, min = 10, max = 20 }, -- wereboar loincloth
		{ id = 22184, min = 25, max = 50 }, -- shamanic talisman
		{ id = 22186, min = 100, max = 200 }, -- raw meat
		{ id = 22188, min = 100, max = 200 }, -- ogre ear stud
		{ id = 22191, min = 50, max = 100 }, -- skull fetish
		{ id = 22729, min = 50, max = 100 }, -- pair of hellflayer horns
		{ id = 23502, min = 50, max = 100 }, -- sparkion claw
		{ id = 23503, min = 50, max = 100 }, -- sparkion tail
		{ id = 23504, min = 50, max = 100 }, -- sparkion legs
		{ id = 23505, min = 50, max = 100 }, -- sparkion stings
		{ id = 23506, min = 50, max = 100 }, -- plasma pearls
		{ id = 23510, min = 50, max = 100 }, -- odd organ
		{ id = 23511, min = 50, max = 100 }, -- curious matter
		{ id = 23514, min = 50, max = 100 }, -- volatile proto matter
		{ id = 23515, min = 50, max = 100 }, -- dangerous proto matter
		{ id = 23516, min = 50, max = 100 }, -- instable proto matter
		{ id = 23518, min = 50, max = 100 }, -- spark sphere
		{ id = 23519, min = 50, max = 100 }, -- frozen lightning
		{ id = 23520, min = 50, max = 100 }, -- plasmatic lightning
		{ id = 23521, min = 25, max = 50 }, -- crystal bone
		{ id = 23523, min = 50, max = 100 }, -- energy ball
		{ id = 24380, min = 50, max = 100 }, -- bone toothpick
		{ id = 24384, min = 50, max = 100 }, -- ancient belt buckle
		{ id = 24385, min = 50, max = 100 }, -- cracked alabaster vase
		{ id = 24938, min = 50, max = 100 }, -- dragon tongue
		{ id = 25691, min = 50, max = 100 }, -- wild flowers
		{ id = 25693, min = 100, max = 200 }, -- shimmering beetles
		{ id = 25695, min = 50, max = 100 }, -- dandelion seeds
		{ id = 25696, min = 50, max = 100 }, -- colourful snail shell
		{ id = 25697, min = 25, max = 50 }, -- green bandage
		{ id = 25699, min = 10, max = 20 }, -- wooden spellbook
		{ id = 25701, min = 50, max = 100 }, -- single human eye
		{ id = 25742, min = 25, max = 50 }, -- fig leaf
		{ id = 27369, min = 250, max = 500 }, -- half-digested stones
		{ id = 27462, min = 100, max = 200 }, -- fox paw
		{ id = 27463, min = 100, max = 200 }, -- werefox tail
		{ id = 27592, min = 25, max = 50 }, -- deepworm spikes
		{ id = 27593, min = 100, max = 200 }, -- deepworm spike roots
		{ id = 27594, min = 50, max = 100 }, -- deepworm jaws
		{ id = 27595, min = 100, max = 200 }, -- tunnel tyrant head
		{ id = 27596, min = 100, max = 200 }, -- tunnel tyrant shell
		{ id = 27597, min = 50, max = 100 }, -- diremaw brainpan
		{ id = 27598, min = 50, max = 100 }, -- diremaw legs
		{ id = 27599, min = 100, max = 200 }, -- cave devourer eyes
		{ id = 27600, min = 100, max = 200 }, -- cave devourer maw
		{ id = 27601, min = 100, max = 200 }, -- cave devourer legs
		{ id = 27602, min = 250, max = 500 }, -- chasm spawn head
		{ id = 27603, min = 50, max = 100 }, -- chasm spawn abdomen
		{ id = 27604, min = 250, max = 500 }, -- chasm spawn tail
		{ id = 27606, min = 100, max = 200 }, -- stonerefiner's skull
		{ id = 28566, min = 250, max = 500 }, -- silken bookmark
		{ id = 28568, min = 250, max = 500 }, -- inkwell (black)
		{ id = 28569, min = 250, max = 500 }, -- book page
		{ id = 28570, min = 250, max = 500 }, -- glowing rune
		{ id = 28822, min = 10, max = 20 }, -- damaged armor plates
		{ id = 28823, min = 10, max = 20 }, -- falcon crest
		{ id = 30005, min = 50, max = 100 }, -- dream essence egg
		{ id = 30058, min = 250, max = 500 }, -- ice flower
		{ id = 31331, min = 10, max = 20 }, -- empty honey glass
		{ id = 31438, min = 25, max = 50 }, -- sphinx tiara
		{ id = 31439, min = 50, max = 100 }, -- manticore tail
		{ id = 31440, min = 25, max = 50 }, -- manticore ear
		{ id = 31441, min = 100, max = 200 }, -- lamassu hoof
		{ id = 31442, min = 50, max = 100 }, -- lamassu horn
		{ id = 31443, min = 25, max = 50 }, -- fafnar symbol
		{ id = 31558, min = 50, max = 100 }, -- red goanna scale
		{ id = 31559, min = 25, max = 50 }, -- blue goanna scale
		{ id = 31560, min = 100, max = 200 }, -- goanna meat
		{ id = 31561, min = 10, max = 20 }, -- goanna claw
		{ id = 31678, min = 50, max = 100 }, -- cobra crest
		{ id = 32698, min = 25, max = 50 }, -- ensouled essence
		{ id = 33929, min = 25, max = 50 }, -- rod
		{ id = 33932, min = 25, max = 50 }, -- head (many faces)
		{ id = 33933, min = 25, max = 50 }, -- apron
		{ id = 33934, min = 10, max = 20 }, -- telescope eye
		{ id = 33935, min = 10, max = 20 }, -- crown (plant)
		{ id = 33936, min = 25, max = 50 }, -- hand
		{ id = 33937, min = 25, max = 50 }, -- head (brachiodemon)
		{ id = 33938, min = 25, max = 50 }, -- roots
		{ id = 33943, min = 50, max = 100 }, -- werehyaena nose
		{ id = 33944, min = 10, max = 20 }, -- werehyaena talisman
		{ id = 33945, min = 50, max = 100 }, -- ivory carving
		{ id = 33982, min = 10, max = 20 }, -- crawler's essence
		{ id = 34014, min = 10, max = 20 }, -- jaws
		{ id = 34138, min = 25, max = 50 }, -- capricious heart
		{ id = 34139, min = 25, max = 50 }, -- infernal heart
		{ id = 34141, min = 10, max = 20 }, -- mould heart
		{ id = 34142, min = 25, max = 50 }, -- distorted heart
		{ id = 34143, min = 10, max = 20 }, -- vibrant heart
		{ id = 34144, min = 10, max = 20 }, -- vibrant robe
		{ id = 34145, min = 25, max = 50 }, -- capricious robe
		{ id = 34146, min = 25, max = 50 }, -- infernal robe
		{ id = 34148, min = 25, max = 50 }, -- mould robe
		{ id = 34149, min = 25, max = 50 }, -- distorted robe
		{ id = 34160, min = 25, max = 50 }, -- lion crest
		{ id = 34162, min = 50, max = 100 }, -- lion cloak patch
		{ id = 35571, min = 10, max = 20 }, -- small treasure chest
		{ id = 35572, min = 250, max = 500 }, -- pirate coin
		{ id = 35573, min = 50, max = 100 }, -- pirat's tail
		{ id = 35574, min = 50, max = 100 }, -- shark fins
		{ id = 35596, min = 50, max = 100 }, -- mouldy powder
		{ id = 36769, min = 50, max = 100 }, -- lavaworm spike roots
		{ id = 36770, min = 25, max = 50 }, -- lavaworm spikes
		{ id = 36771, min = 10, max = 20 }, -- lavaworm jaws
		{ id = 36772, min = 50, max = 100 }, -- streaked devourer eyes
		{ id = 36773, min = 100, max = 200 }, -- streaked devourer maw
		{ id = 36774, min = 25, max = 50 }, -- streaked devourer legs
		{ id = 36775, min = 50, max = 100 }, -- eyeless devourer maw
		{ id = 36776, min = 25, max = 50 }, -- eyeless devourer legs
		{ id = 36777, min = 10, max = 20 }, -- eyeless devourer tongue
		{ id = 36778, min = 25, max = 50 }, -- blemished spawn head
		{ id = 36779, min = 50, max = 100 }, -- blemished spawn abdomen
		{ id = 36780, min = 10, max = 20 }, -- blemished spawn tail
		{ id = 36781, min = 25, max = 50 }, -- varnished diremaw brainpan
		{ id = 36782, min = 25, max = 50 }, -- varnished diremaw legs
		{ id = 36783, min = 10, max = 20 }, -- tremendous tyrant head
		{ id = 36784, min = 25, max = 50 }, -- tremendous tyrant shell
		{ id = 36785, min = 25, max = 50 }, -- lavafungus head
		{ id = 36786, min = 100, max = 200 }, -- lavafungus ring
		{ id = 36787, min = 10, max = 20 }, -- cave chimera head
		{ id = 36788, min = 25, max = 50 }, -- cave chimera leg
		{ id = 36789, min = 10, max = 20 }, -- afflicted strider head
		{ id = 36790, min = 25, max = 50 }, -- afflicted strider worms
		{ id = 36805, min = 250, max = 500 }, -- carnisylvan finger
		{ id = 36806, min = 250, max = 500 }, -- carnisylvan bark
		{ id = 36807, min = 10, max = 20 }, -- human teeth
		{ id = 36820, min = 10, max = 20 }, -- bashmu fang
		{ id = 36821, min = 25, max = 50 }, -- bashmu tongue
		{ id = 36822, min = 10, max = 20 }, -- scorpion charm
		{ id = 36823, min = 25, max = 50 }, -- bashmu feather
		{ id = 36971, min = 10, max = 20 }, -- girtablilu warrior carapace
		{ id = 36972, min = 25, max = 50 }, -- old girtablilu carapace
		{ id = 37109, min = 50, max = 100 }, -- sliver
		{ id = 37110, min = 5, max = 10 }, -- exalted core
		{ id = 39375, min = 100, max = 200 }, -- sulphider shell
		{ id = 39376, min = 250, max = 500 }, -- sulphur powder
		{ id = 39377, min = 50, max = 100 }, -- gore horn
		{ id = 39378, min = 50, max = 100 }, -- sabretooth fur
		{ id = 39379, min = 50, max = 100 }, -- emerald tortoise shell
		{ id = 39380, min = 100, max = 200 }, -- undertaker fangs
		{ id = 39381, min = 250, max = 500 }, -- nighthunter wing
		{ id = 39382, min = 25, max = 50 }, -- prehemoth horns
		{ id = 39383, min = 50, max = 100 }, -- prehemoth claw
		{ id = 39384, min = 100, max = 200 }, -- stalking seeds
		{ id = 39386, min = 25, max = 50 }, -- mantosaurus jaw
		{ id = 39387, min = 25, max = 50 }, -- headpecker beak
		{ id = 39388, min = 50, max = 100 }, -- headpecker feather
		{ id = 39389, min = 25, max = 50 }, -- ripptor claw
		{ id = 39391, min = 25, max = 50 }, -- ripptor scales
		{ id = 39392, min = 25, max = 50 }, -- gorerilla mane
		{ id = 39393, min = 25, max = 50 }, -- gorerilla tail
		{ id = 39394, min = 25, max = 50 }, -- cry-stal
		{ id = 39395, min = 50, max = 100 }, -- mercurial wing
		{ id = 39401, min = 25, max = 50 }, -- makara fin
		{ id = 39402, min = 25, max = 50 }, -- makara tongue
		{ id = 39406, min = 25, max = 50 }, -- coral branch
		{ id = 39407, min = 50, max = 100 }, -- flotsam
		{ id = 39408, min = 10, max = 20 }, -- small tropical fish
		{ id = 39409, min = 25, max = 50 }, -- two-headed turtle heads
		{ id = 39410, min = 100, max = 200 }, -- hydrophytes
		{ id = 39411, min = 25, max = 50 }, -- naga armring
		{ id = 39412, min = 50, max = 100 }, -- naga earring
		{ id = 39413, min = 250, max = 500 }, -- naga archer scales
		{ id = 39414, min = 250, max = 500 }, -- naga warrior scales
		{ id = 40527, min = 10, max = 20 }, -- rotten feather
		{ id = 40528, min = 25, max = 50 }, -- ritual tooth
		{ id = 40582, min = 50, max = 100 }, -- crab man claws
		{ id = 40583, min = 25, max = 50 }, -- liodile fang
		{ id = 40584, min = 25, max = 50 }, -- boar man hoof
		{ id = 40585, min = 25, max = 50 }, -- harpy feathers
		{ id = 40586, min = 25, max = 50 }, -- carnivostrich feather
		{ id = 40587, min = 25, max = 50 }, -- rhindeer antlers
		{ id = 43729, min = 100, max = 200 }, -- werecrocodile tongue
		{ id = 43730, min = 100, max = 200 }, -- weretiger tooth
		{ id = 43731, min = 50, max = 100 }, -- werepanther claw
		{ id = 43732, min = 10, max = 20 }, -- silver moon coin
		{ id = 43734, min = 10, max = 20 }, -- golden sun coin
		{ id = 43846, min = 10, max = 20 }, -- decayed finger bone
		{ id = 43847, min = 5, max = 10 }, -- rotten vermin ichor
		{ id = 43848, min = 10, max = 20 }, -- worm sponge
		{ id = 43849, min = 25, max = 50 }, -- rotten roots
		{ id = 43850, min = 25, max = 50 }, -- dark obsidian splinter
		{ id = 43851, min = 10, max = 20 }, -- darklight matter
		{ id = 43852, min = 25, max = 50 }, -- darklight basalt chunk
		{ id = 43853, min = 25, max = 50 }, -- darklight core
		{ id = 44438, min = 50, max = 100 }, -- broken mitmah necklace
		{ id = 44439, min = 100, max = 200 }, -- crystal of the mitmah
		{ id = 44440, min = 50, max = 100 }, -- yapunac dagger
		{ id = 44743, min = 50, max = 100 }, -- nimmersatt's seal
		{ id = 44744, min = 25, max = 50 }, -- molten dragon essence
		{ id = 44745, min = 10, max = 20 }, -- mega dragon heart
		{ id = 44746, min = 50, max = 100 }, -- dragolisk eye
		{ id = 44747, min = 50, max = 100 }, -- dragolisk poison gland
		{ id = 44748, min = 50, max = 100 }, -- wardragon claw
		{ id = 44749, min = 50, max = 100 }, -- wardragon tooth
		{ id = 48252, min = 10, max = 20 }, -- brigadeiro
		{ id = 48255, min = 10, max = 20 }, -- lime tart
		{ id = 48508, min = 25, max = 50 }, -- amber souvenir
		{ id = 48509, min = 10, max = 20 }, -- resinous fish fin
		{ id = 48510, min = 10, max = 20 }, -- demon root
		{ id = 48511, min = 10, max = 20 }, -- resin parasite
		{ id = 50056, min = 100, max = 200 }, -- brinebrute claw
		{ id = 50057, min = 10, max = 20 }, -- sineater wing
		{ id = 50058, min = 10, max = 20 }, -- broodrider saddle
		{ id = 50059, min = 10, max = 20 }, -- gorger antlers
		{ id = 52633, min = 25, max = 50 }, -- night harpy feathers
		{ id = 52662, min = 10, max = 20 }, -- silver poniard
		{ id = 52663, min = 50, max = 100 }, -- cuirass plate
		{ id = 52664, min = 25, max = 50 }, -- stag parchment
		{ id = 52705, min = 25, max = 50 }, -- necromantic core
		{ id = 52706, min = 25, max = 50 }, -- toe nails
		{ id = 52707, min = 50, max = 100 }, -- giant tusk
		{ id = 52718, min = 50, max = 100 }, -- deadly fangs
		{ id = 52719, min = 50, max = 100 }, -- crystallized death
		{ id = 52720, min = 10, max = 20 }, -- cluster of crystallized death
		{ id = 53002, min = 25, max = 50 }, -- gold tooth
		{ id = 53003, min = 25, max = 50 }, -- lizard tail
		{ id = 53004, min = 25, max = 50 }, -- infernoid ember
	}
end
