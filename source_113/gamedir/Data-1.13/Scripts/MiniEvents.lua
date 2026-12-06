--[[
For inner workings, see MiniEvents.h/cpp

It is *HIGHLY* recommend that you make backup of this file before modifying it.

Main entry points are at the bottom of this file: BeginRandomEvent() and BeginSpecificEvent()
You will probably only need to modify the Events and HiddenEvents tables.

Available calls:
CResolveEvent(text, nextEventId, hoursToNextEvent)
	- this is the exit handler for an event.
	- this MUST be called at the end of each event's Resolution function.
	- text appears in the message box after the player clicks on either button. It will be truncated to 450 characters.
	- nextEventId is optional. If specified, the next mini event will be triggered through BeginSpecificEvent() instead of BeginRandomEvent(), with this value as the eventId parameter.
	- hoursToNextEvent is optional. If specified, the next mini event will trigger in this many hours (must be an integer greater than zero). This timer IGNORES the minimum/maximum time between events defined by the user in JA2_Options.ini.
	- does not return anything
CScreenMsg(text)
	- text appears in the message log (bottom left in the strategic view)
	- does not return anything

CAddIntel(amount) returns {true/false}
	- amount can be positive (for credits) or negative (for debits)
	- if the player has Intel disabled, this instead adds or subtracts cash, at an exchange rate of 1 intel = $500
	- returns true on a successful transaction and false on an unsuccessful transaction
CAddMoneyToPlayerAccount(amount, negativeZeroesAccount) returns {true/false}
	- amount can be positive (for credits) or negative (for debits)
	- negativeZeroesAccount is optional. if true, a negative transaction will always succeed, setting the player's balance to zero if the debit exceeds it.
	  if negativeZeroesAccount is omitted, or false, the transaction will fail if the player's balance is less than the debit.
	- returns true on a successful transaction and false on an unsuccessful transaction
CAddSkill(profileId, skillId)
	- adds a skill to the specified merc if allowable. ie, you can't add auto weapons to a merc with two levels of it already.
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- skillId must be a value from the SKILLS enum below
	- does not return anything
CAddTownLoyalty(townId, amount)
	- townId must be a value from the TOWNS enum below
	- amount can be positive or negative
	- note that this is not percentage change. This applies a number of "points" to the town's loyalty, and the amount of points required for a 1% change may be
	  slightly different for each town (see Cities.xml, townRebelSentiment for each town's modifier).
	- does not return anything
CAdjustBreathMax(profileId, amount)
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- amount can be positive or negative
	- does not return anything
CAdjustEnemyStrengthInSector(x, y, admin, troop, elite, robot, jeep, tank)
	- adjusts the number of enemy types in the specified sector
	- x, y are sector coordinates (z will be 0)
	- admin/troop/elite/robot/jeep/tank are additions or subtractions to the sector
	- the number of each enemy is bound between 0 and 30 (ie, you can have 20 admins and 20 troops, but not 40 admins)
	- if the ASD is disabled, robots/jeeps/tanks will be set to 0
	- does not return anything
CAdjustMorale(profileId, amount)
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- amount can be any nonzero positive or negative value
	- does not return anything
CAdjustStat(profileId, stat, amount)
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- stat must be a value from the STATS enum below
	- amount can be positive or negative
	- negative amounts can be healed by doctoring. Note that only physical stats can be healed (LIFE, STRENGTH, DEXTERITY, AGILITY, WISDOM).
	- experience level cannot be modified.
	- does not return anything
CAdjustVehicleFuel(profileId, amount) returns {success, vehicleName}
	- adds or subtracts fuel from a vehicle
	- profileId is a merc's ID, and is used to determine which vehicle to affect (meaning that the merc has to be sitting in a vehicle)
	- amount can be positive (add fuel) or negative (lose fuel)
	- returns {success, vehicleName}, where success is true/false, and vehicleName is the name of the affected vehicle
CAdjustVehicleHealth(profileId, amount) returns {success, vehicleName}
	- repairs or damages a vehicle
	- profileId is a merc's ID, and is used to determine which vehicle to affect (meaning that the merc has to be sitting in a vehicle)
	- amount can be positive (repair/gain hp) or negative (damage/lose hp)
	- returns {success, vehicleName}, where success is true/false, and vehicleName is the name of the affected vehicle
CApplyPermanentStatDamage(profileId, stat, amount)
	- this reduces a merc's stats. Unlike CAdjustStat, stats reduced by this call CANNOT be healed through surgery (doctoring or visiting the hospital). 
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- stat must be a value from the STATS enum below
	- amount must be positive, or this will have no effect
	- does not return anything
CApplyDamage(profileId, amount)
	- this reduces a merc's current health
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- amount can be positive or negative. If positive, damages a merc. If negative, heals a merc.
	- this can kill a merc if their health is reduced to 0!
	- does not return anything
CCheckForAssignment(assignmentId, x, y, z) returns {true/false, nickname, id}
	- assignmentId must be a value from the ASSIGNMENTS enum below
	- x, y, z indicate the sector coordinates to check. These are optional. If excluded, searches through all mercs.
	- special case: you can check for ASSIGNMENTS.ON_DUTY and this will return true if any merc is in a squad (ie, SQUAD_1 through SQUAD_20)
	- returns true if ANY merc in the sector is on the specified assignment, false otherwise. nickname is the name of a random merc on the assignment, and id is their profileId.
CCheckForSkill(skillId) returns {result, nickname, id}
CCheckForSkill(skillId, x, y, z) returns {result, nickname, id}
CCheckForSkill(skillId, profileId) returns {result, nickname, id}
	- new trait system only
	- skillId must be a value from the SKILLS enum below
	- x, y, z indicate the sector coordinates to check. These are optional. If excluded, searches through all mercs.
	- profileId is optional. If included, only checks the specified merc.
	- returns {result, nickname, id}, where result is true if ANY merc has the specified skill, false otherwise. nickname is the name of a random merc with the skill, and id is their profileId.
CCheckForSleep(profileId) returns {true/false}
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- returns true if the merc with the specified profileId is sleeping
CCheckForTravel(profileId) returns {true/false}
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- returns true if the merc with the specified profileId is travelling between sectors
CCheckForTravelOnFoot(profileId) returns {true/false}
	- returns true if the merc with the specified profileId is travelling between sectors on foot
CCheckForTravelInHelicopter(profileId) returns {true/false}
	- returns true if the merc with the specified profileId is travelling between sectors in a helicopter
CCreateMilitia(greenMilitia, regularMilitia, eliteMilitia, x, y)
	- input parameters must be positive and indicate how much of each type of militia to create
	- militia will be created in the sector of the affected mercs
	- x, y indicate the sector coordinates to create the militia. Note that Z is excluded as militia cannot be placed underground.
	- does not return anything
CGetCoordinates(profileId) returns {x, y, z}
	- returns the x/y/z coordinates of the merc with the specified profileId
CGetHealth(profileId) returns {currentLife, maxLife}
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- returns the current and max health of the specified merc. If no merc could be found, returns { 0, 0 }
CGetHoursRemainingOnMiniEvent(profileId) returns {hours}
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- returns the hours remaining. -1 if the profileId does not match any mercs in the user's party
CGetSectorIDString(x, y, z) returns {sectorIdString}
	- x, y, z indicate the sector coordinates to check
	- returns a string containing the sector code and the name of the sector. This is the same as what the player sees in the bottom right corner of the strategic view.
CGetSkills(profileId)
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- returns a table of the merc's skills, indexed as an array (eg, { [1] = SKILLS.AUTO_WEAPONS, [2] = SKILLS.ATHLETICS })
CGetStat(stat) returns {statValue, nickname, id}
CGetStat(stat, x, y, z) returns {statValue, nickname, id}
CGetStat(stat, profileId) returns {statValue, nickname, id}
	- stat must be a value from the STATS enum below
	- note that LIFE refers to max health, not current health
	- x, y, z indicate the sector coordinates to check
	- profileId is optional. If specified, gets the stat of that merc. If not, gets the highest stat of any merc in the specified sector.
	- returns the value of the specified stat, the nickname of that merc, and the merc's profileId. The nickname and id are returned regardless of whether you input a profileId or not.
CGetProgress() returns {progress}
	- returns a value between 0 (just started the game) and 100 (at/near endgame)
CGetTownId(x, y) returns {townId, townName}
	- x, y indicate the sector coordinates to check
	- returns a town id, which will match up with the TOWNS enum below. Also returns the name of the town as defined in Cities.xml
CSendMercOnMiniEvent(profileId, hours)
	- if called with CSetMercCoordinates(), this should be called SECOND.
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- hours is the amount of time that the specified merc will be unavailable. Overrides any existing hours. Valid range is 1-65535.
	- does not return anything
CSetEnemyGroupVisibility(flag, x, y)
	- x, y are sector coordinates to flag, and are optional.
	- if x and y are not provided, this affects every sector on the map. otherwise, visibility is only flagged for the specified sector
	- visibility will be turned off automatically every hour (:00) as the visibility flag is shared with facilities. this means that a facility that generates sector visibility will be affected for at most 1 hour.
	- flag is either true or false
	- does not return anything
CSetMercCoordinates(profileId, x, y, z)
	- if called with CSendMercOnMiniEvent(), this should be called FIRST.
	- profileId is a merc's ID, which was passed in through BeginRandomEvent or BeginSpecificEvent
	- x, y, z are the coordinates to move to. Make sure the coordinates are valid! For z, 0 is ground level, 1 is 1 level below ground, etc.
	- does not return anything



Events should be formatted as follows:
	[<index>] = -- index must be a positive nonzero integer
	{
		INIT = function(mercList)
			-- in here, you can define how an event behaves. Note that mercList contains *all* of the player's mercs, formatted { nickname = profileId }
			-- this function MUST return a table with four elements: BodyText, TopButtonText, BottomButtonText, and Resolution
			-- Resolution is a function which contains one input parameter: a boolean indicating whether the player clicked the top button or not
			-- *IMPORTANT* Resolution MUST call CResolveEvent() at some point. This call wraps up the event and queues up the next one. If an integer value is passed as CResolveEvent's second parameter,
			   then the next mini event will be called through BeginSpecificEvent.
			-- example:

			return {
				BodyText = "Этот текст отображается в основном теле окна сообщения.",
				TopButtonText = "Текст верхней кнопки.",
				BottomButtonText = "Текст нижней кнопки.",
				Resolution = function(result)
					if result then
						CResolveEvent("Вы нажали верхнюю кнопку")
					else
						CResolveEvent("Вы нажали нижнюю кнопку", 3)
					end
				end
			}
		end
	}

You can use tables to categorize and organize events as you see fit (eg for solo events, chained events, group events, daytime/nighttime events, etc).

Please ensure that index is unique for each event. Indices should also be sequential to make randomization easier.
TopButtonText and BottomButtonText will be truncated to 60 characters.
BodyText will be truncated to 450 characters.
The string in CResolveEvent will be truncated to 450 characters.
If you specify a second parameter in CResolveEvent, the next mini event will be triggered through BeginSpecificEvent with that value as its first parameter (eventId).

]]

-- enums follow. Please do not modify these unless there have been code changes.
local ASSIGNMENTS =
{
	SQUAD_1 = 0,
	SQUAD_2 = 1,
	SQUAD_3 = 2,
	SQUAD_4 = 3,
	SQUAD_5 = 4,
	SQUAD_6 = 5,
	SQUAD_7 = 6,
	SQUAD_8 = 7,
	SQUAD_9 = 8,
	SQUAD_10 = 9,
	SQUAD_11 = 10,
	SQUAD_12 = 11,
	SQUAD_13 = 12,
	SQUAD_14 = 13,
	SQUAD_15 = 14,
	SQUAD_16 = 15,
	SQUAD_17 = 16,
	SQUAD_18 = 17,
	SQUAD_19 = 18,
	SQUAD_20 = 19,
	ON_DUTY = 20,
	DOCTOR = 21,
	PATIENT = 22,
	VEHICLE = 23,
	IN_TRANSIT = 24,
	REPAIR = 25,
	RADIO_SCAN = 26,
	TRAIN_SELF = 27,
	TRAIN_TOWN = 28,
	ASSIGNMENT_UNUSED = 29,
	TRAIN_TEAMMATE = 30,
	TRAIN_BY_OTHER = 31,
	MOVE_EQUIPMENT = 32,
	FACILITY_STAFF = 33,
	FACILITY_EAT = 34,
	FACILITY_REST = 35,
	FACILITY_INTERROGATE_PRISONERS = 36,
	ASSIGNMENT_DEAD = 37,
	ASSIGNMENT_UNCONCIOUS = 38, -- unused
	ASSIGNMENT_POW = 39,
	ASSIGNMENT_HOSPITAL = 40,
	ASSIGNMENT_EMPTY = 41,
	FACILITY_PRISON_SNITCH = 42,
	FACILITY_SPREAD_PROPAGANDA = 43,
	FACILITY_SPREAD_PROPAGANDA_GLOBAL = 44,
	FACILITY_GATHER_RUMOURS = 45,
	SNITCH_SPREAD_PROPAGANDA = 46,
	SNITCH_GATHER_RUMOURS = 47,
	FACILITY_STRATEGIC_MILITIA_MOVEMENT = 48,
	DISEASE_DIAGNOSE = 49,
	DISEASE_DOCTOR_SECTOR = 50,
	FACILITY_DOCTOR = 51,
	FACILITY_PATIENT = 52,
	FACILITY_REPAIR = 53,
	FORTIFICATION = 54,
	TRAIN_WORKERS = 55,
	CONCEALED = 56,
	GATHERINTEL = 57,
	DOCTOR_MILITIA = 58,
	DRILL_MILITIA = 59,
	BURIAL = 60,
	ADMINISTRATION = 61,
	EXPLORATION = 62,
	ASSIGNMENT_MINIEVENT = 63,
}

local SKILLS =
{
	AUTO_WEAPONS = 1,
	HEAVY_WEAPONS = 2,
	MARKSMAN = 3,
	HUNTER = 4,
	GUNSLINGER = 5,
	HAND_TO_HAND = 6,
	DEPUTY = 7,
	TECHNICIAN = 8,
	PARAMEDIC = 9,
	AMBIDEXTROUS = 10,
	MELEE = 11,
	THROWING = 12,
	NIGHT_OPS = 13,
	STEALTHY = 14,
	ATHLETICS = 15,
	BODYBUILDING = 16,
	DEMOLITIONS = 17,
	TEACHING = 18,
	SCOUTING = 19,
	COVERT_OPS = 20,
	RADIO_OPERATOR = 21,
	SNITCH = 22,
	SURVIVAL = 23,
}

local STATS =
{
	LIFE = 0,
	STRENGTH = 1,
	AGILITY = 2,
	DEXTERITY = 3,
	WISDOM = 4,
	LEADERSHIP = 5,
	MARKSMANSHIP = 6,
	MECHANICAL = 7,
	EXPLOSIVE = 8,
	MEDICAL = 9,
	EXPLEVEL = 10,
}

-- This enum needs to match the uiIndex of each town as defined in Cities.xml
local TOWNS = 
{
	NO_TOWN  = 0,
	OMERTA   = 1,
	DRASSEN  = 2,
	ALMA     = 3,
	GRUMM    = 4,
	CAMBRIA  = 6,
	SANMONA  = 7,
	ESTONI   = 8,
	BALIME   = 10,
	MEDUNA   = 11,
	CHITZENA = 12,
}
-- end enums

-- Mini event variables and functions follow. Please do not modify these unless you know what you are doing.
math.randomseed(os.time())
local eventResolver

-- initialize the mini event and show the user a popup box
function ShowMsgBox(event)
	eventResolver = event.Resolution
	CMsgBox(event.TopButtonText, event.BottomButtonText, event.BodyText)
end


-- resolve the mini event
function ResolveMsgBox(result)
	if eventResolver ~= nil then
		eventResolver(result)
	end
end

function GetMercIdFromName(mercList, name)
	for k, v in pairs(mercList) do
		if name == k then
			return v
		end
	end

	return -1
end

function GetRandomMerc(mercList)
	local selectedName, selectedProfileId
	local count = 0
	for name, profileId in pairs(mercList) do
		count = count + 1
		if math.random() <= 1/count then
			selectedName = name
			selectedProfileId = profileId
		end
	end

	return selectedName, selectedProfileId
end

function Get2RandomMercs(mercList)
	local count = 0
	for k, v in pairs(mercList) do
		count = count + 1
	end

	if count <= 2 then
		return mercList
	end

	local ret = {}

	local r1 = math.random(1, count)
	local r2 = math.random(1, count-1)
	if r1 == r2 then
		r2 = r2 + 1
	end

	count = 1
	for k, v in pairs(mercList) do
		if r1 == count then
			ret[1] = { Name = k, Id = v }
		elseif r2 == count then
			ret[2] = { Name = k, Id = v }
		end
		count = count + 1
	end

	return ret
end

function GetAllMercsInSector(mercList, x, y, z)
	local mercsInSector = {}
	for name,id in pairs(mercList) do
		local xx, yy, zz = CGetCoordinates(id)
		if x == xx and y == yy and z == zz then
			mercsInSector[name] = id
		end
	end

	return mercsInSector
end

function GetAllMercsInRandomSector(mercList)
	local name, id = GetRandomMerc(mercList)
	local x, y, z = CGetCoordinates(id)
	local mercs = GetAllMercsInSector(mercList, x, y, z)

	return mercs, { X = x, Y = y, Z = z }
end

function GetMercsInTown(mercList)
	local mercsInTown = {}

	for name, id in pairs(mercList) do
		x, y, z = CGetCoordinates(id)
		townId, _ = CGetTownId(x, y)

		if townId == TOWNS.OMERTA
		or townId == TOWNS.DRASSEN
		or townId == TOWNS.ALMA
		or townId == TOWNS.GRUMM
		or townId == TOWNS.CAMBRIA
		or townId == TOWNS.SANMONA
		or townId == TOWNS.ESTONI
		or townId == TOWNS.BALIME
		or townId == TOWNS.MEDUNA
		or townId == TOWNS.CHITZENA then
			mercsInTown[name] = id
		end
	end

	return mercsInTown
end

function GetLargestMercGroup(mercList)
	local bestCount = 0
	local bestSector = {x=0, y=0, z=0}

	for name, id in pairs(mercList) do
		local x, y, z = CGetCoordinates(id)
		local mercs = GetAllMercsInSector(mercList, x, y, z)
		local count = 0 
		for k,v in pairs(mercs) do
			count = count + 1
		end

		if count > bestCount then
			bestCount = count
			bestSector = { x=x, y=y, z=z }
		end
	end

	return GetAllMercsInSector(mercList, bestSector.x, bestSector.y, bestSector.z)
end
-- end mini event variables and functions

-- Events follow
Events =
{
	-- note that 0 is not a valid index!
	[1] = -- berries
	{
		INIT = function(mercList)
			local mercs, sector = GetAllMercsInRandomSector(mercList)
			local sectorStr = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			local BODY = string.format("[%s] Ваши наёмники слегка проголодались и наткнулись на заросли кустов с красными ягодами. Выглядят они аппетитно, но бойцы сомневаются — вдруг ядовитые?", sectorStr)
			local BTN1 = "Съесть ягоды."
			local BTN2 = "Пройти мимо."
			local RESOLVE = function(topButton)
				if (topButton) then
					local result, skillOwnerName, skillOwnerId = CCheckForSkill(SKILLS.SURVIVAL, sector.X, sector.Y, sector.Z)

					if result then 
						CResolveEvent(string.format("[ВЫЖИВАНИЕ][Без эффекта] Отряд набирает полные горсти ягод и уже готов их слопать, но %s вовремя замечает, что они ядовиты, и кричит об этом. Бойцы выбрасывают ягоды обратно в кусты — немного расстроенные, но благодарные.", skillOwnerName))
					else
						for name, id in pairs(mercs) do
							CAdjustBreathMax(id, -25)
						end
						CResolveEvent("[Все: -Энергия] Отряд набирает полные горсти ягод и с аппетитом их уплетает. Вкуснее ягод они в жизни не пробовали. Лучшее решение за весь день... пока не скрутило животы. Когда буря утихает, все чувствуют себя выжатыми.")
					end
				else
					CResolveEvent("[Без эффекта] Не желая жалеть о глупом поступке, наёмники воздерживаются от ягод и продолжают путь.")
				end
			end

			return { TopButtonText = BTN1, BottomButtonText = BTN2, BodyText = BODY, Resolution = RESOLVE }
		end
	},
	[2] = -- berries
	{
		INIT = function(mercList)
			local mercs, sector = GetAllMercsInRandomSector(mercList)
			local sectorStr = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Ваши наёмники слегка проголодались и наткнулись на заросли кустов с зелёными ягодами. Выглядят они аппетитно, но бойцы сомневаются — вдруг ядовитые?", sectorStr),
				TopButtonText = "Съесть ягоды.",
				BottomButtonText = "Пройти мимо.",
				Resolution = function(topButton)
					if (topButton) then
						for name, id in pairs(mercs) do
							CAdjustMorale(id, 3)
						end
						CResolveEvent("[Все: +Боевой дух] Отряд набирает полные горсти ягод и с аппетитом их уплетает. Вкуснее ягод они в жизни не пробовали. Лучшее решение за весь день!")
					else
						CResolveEvent("[Без эффекта] Не желая жалеть о глупом поступке, наёмники воздерживаются от ягод и продолжают путь.")
					end
				end
			}
		end
	},
	[3] = -- puppy
	{
		INIT = function(mercList)
			local mercs, sector = GetAllMercsInRandomSector(mercList)
			local sectorStr = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Тихий шорох в соседних кустах настораживает отряд. Бойцы падают на землю, готовясь к засаде. Внезапно из зарослей выбегает маленький щенок, звонко тявкает и виляет хвостом. Что такой кроха делает здесь один?", sectorStr),
				TopButtonText = "Оставить его.",
				BottomButtonText = "Поискать хозяина.",
				Resolution = function(topButton)
					if topButton then
						CResolveEvent("[Без эффекта] Щенку не удаётся растопить сердца ваших наёмников. Отряд идёт дальше, оставляя малыша на произвол судьбы.")
					else
						name, id = GetRandomMerc(mercs)
						for k, v in pairs(mercs) do
							CAdjustMorale(v, 2)
							CAdjustBreathMax(v, -10)
						end
						
						CResolveEvent(string.format("[Все: -Энергия, +Боевой дух] Поиски занимают немало времени, но вскоре отряд встречает молодую девушку, отчаянно зовущую кого-то в чаще. Щенок выпрыгивает из рук %s и бросается к ней. Девушка с облегчением благодарит бойцов и убегает в сторону города.", name))
					end
				end
			}
		end
	},
	[4] = -- lockbox
	{
		INIT = function(mercList)
			local mercs, sector = GetAllMercsInRandomSector(mercList)
			local sectorStr = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			mecVal, mecName = CGetStat(STATS.MECHANICAL, sector.X, sector.Y, sector.Z)
			expVal, expName = CGetStat(STATS.EXPLOSIVE, sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Блеск в траве привлекает внимание наёмников. Подойдя ближе, они видят потрёпанный усиленный сейф. Он проржавел и явно пролежал здесь не один год. Бойцы держат дистанцию — вдруг ловушка.", sectorStr),
				TopButtonText = string.format("Пусть %s попробует взломать замок.", mecName),
				BottomButtonText = string.format("Пусть %s взорвёт ящик.", expName),
				Resolution = function(topButton)
					if topButton then
						if mecVal >= 75 then
							id = GetMercIdFromName(mercs, mecName)
							CAddIntel(50)
							if id ~= -1 then
								CAdjustStat(id, STATS.MECHANICAL, 1)
							end
							
							CResolveEvent("[Успех, +Разведданные, +МЕХ] Сейф распахивается, а внутри — документы в удивительно хорошем состоянии. Похоже, это был чей-то тайник. Эти бумаги явно заинтересуют нужных людей.")
						else
							id = GetMercIdFromName(mercs, mecName)
							if id ~= -1 then
								CAdjustMorale(id, -1)
							end

							CResolveEvent(string.format("[Провал][-Боевой дух] %s всё сильнее злится, безуспешно ковыряясь в замке. В конце концов нервы сдают, и боец разряжает обойму прямо в ящик, превратив ценные документы в дырявую макулатуру.", mecName))
						end
					else
						id = GetMercIdFromName(mercs, expName)

						if id ~= -1 then
							CAdjustStat(id, STATS.EXPLOSIVE, 1)
						end

						if expVal >= 70 then
							CResolveEvent(string.format("[Успех, +ОПТ] %s отводит отряд на безопасное расстояние и подрывает ящик. Раздаётся сочный хлопок, поднимается облачко дыма. Больше этот хлам никому не помешает.", expName))
						else
							CApplyDamage(id, 15)
							CResolveEvent(string.format("[Успех(?), +ОПТ, -Здоровье] Заложив небольшой заряд, %s радостно жмёт на большую красную кнопку и... ничего. Затем делает ошибку новичка — подходит проверить ящик, и тут-то рвануло. %s отбрасывает взрывом, слегка помяв. Хорошо хоть ближе не подошёл.", expName, expName))
						end
					end
				end
			}
		end
	},
	[5] = -- defectors
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Небольшая группа солдат окликает отряд; наёмники мгновенно разворачиваются и вскидывают стволы. Но солдаты подняли руки, а оружие закинули за спину. «Не стреляйте! — кричат они. — Мы хотим дезертировать». Сказав это, они замирают. Повисает тишина.", sectorIdString),
				TopButtonText = "Принять их в ряды ополчения.",
				BottomButtonText = "Это ловушка. Расстрелять их.",
				Resolution = function(topButton)
					if topButton then
						CCreateMilitia(math.random(2,5), math.random(2,5), math.random(0,2), sector.X, sector.Y)
						CResolveEvent("[+Ополчение] Услышав ваш ответ, солдаты с облегчением выдыхают. Они бодро подходят к наёмникам и представляются. «Хорошо, что всё так вышло, — говорит один из них. — Теперь мы полностью в вашем распоряжении».")
					else
						for name, id in pairs(mercs) do
							CApplyDamage(id, math.random(0,20))
						end

						CResolveEvent("[Все: -Здоровье] Солдаты едва успевают договорить, как ваши наёмники открывают огонь. Враги застигнуты врасплох, но короткая перестрелка всё же завязывается, прежде чем с ними покончено.")
					end
				end
			}
		end
	},
	[6] = -- rebel runner
	{
		INIT = function(mercList)
			mercs = Get2RandomMercs(mercList)

			return {
				BodyText = string.format("От одного из связных Мигеля приходит сообщение: повстанцам нужен один из ваших наёмников на пару часов. Деталей связная не знает, но уверена, что стрельбы не будет. Наверное. Она также передаёт, что Мигель не примет отказа, но компенсирует потраченное время."),
				TopButtonText = string.format("Отправить %s.", mercs[1].Name),
				BottomButtonText = string.format("Отправить %s.", mercs[2].Name),
				Resolution = function(topButton)
					CAddIntel(20)

					if topButton then
						CAdjustStat(mercs[1].Id, STATS.STRENGTH, 1)
						CAdjustStat(mercs[1].Id, STATS.DEXTERITY, 1)
						CSendMercOnMiniEvent(mercs[1].Id, 8)
						CResolveEvent(string.format("[+Разведданные, %s: +СИЛ, +ЛОВ] Выясняется, что задача сводится к роли «авторитетного надзора» и помощи повстанцам по хозяйству. Работа не самая захватывающая, но %s хотя бы размялся.", mercs[1].Name, mercs[1].Name))
					else
						CAdjustStat(mercs[2].Id, STATS.STRENGTH, 1)
						CAdjustStat(mercs[2].Id, STATS.DEXTERITY, 1)
						CSendMercOnMiniEvent(mercs[2].Id, 8)
						CResolveEvent(string.format("[+Разведданные, %s: +СИЛ, +ЛОВ] Выясняется, что задача сводится к роли «авторитетного надзора» и помощи повстанцам по хозяйству. Работа не самая захватывающая, но %s хотя бы размялся.", mercs[2].Name, mercs[2].Name))
					end
				end
			}
		end
	},
	[7] = -- bandit ambush
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Из зарослей выскакивает банда вооружённых людей и окружает ваш отряд. Но не успевает прозвучать выстрел, как сзади раздаётся голос: «Эй, опустите стволы. Благодаря этим ребятам мы вообще здесь. Пропустите их — да они вас и так перестреляют». Главарь подмигивает вашим наёмникам.", sectorIdString),
				TopButtonText = "Атаковать бандитов.",
				BottomButtonText = "Идти дальше, не трогая бандитов.",
				Resolution = function(topButton)
					if topButton then
						name, id = GetRandomMerc(mercs)
						CAdjustStat(id, STATS.MARKSMANSHIP, 1)

						for k,v in pairs(mercs) do
							CApplyDamage(v, math.random(0,20))
						end

						CResolveEvent(string.format("[Все: -Здоровье, %s: +МЕТ] Бандиты расслабляются и разворачиваются. Когда они оказываются спиной, ваши наёмники открывают огонь. Кто-то бросается наутёк, остальные отстреливаются, и бой выходит жарким, пока не падает последний бандит.", name))
					else
						CResolveEvent("[Без эффекта] Бандиты слегка разочарованно расступаются, освобождая дорогу и высматривая следующую жертву.")
					end
				end
			}
		end
	},
	[8] = -- airsick
	{
		INIT = function(mercList)
			local foundMercs = {}
			local count = 0
			for k,v in pairs(mercList) do
				result = CCheckForTravelInHelicopter(v)
				if result then
					foundMercs[k] = v
					count = count + 1
				end
			end

			-- if only one merc's flying, do something else
			if count <= 1 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			name, id = GetRandomMerc(foundMercs)

			return {
				BodyText = string.format("[Вертолёт] «Не думал, что тебя укачает, кэп!» — ухмыляется Скайрайдер из кабины. %s тоже так не думал, но сейчас не в состоянии и слова вымолвить. Грохочет не только двигатель вертолёта.", name),
				TopButtonText = string.format("Пусть %s терпит изо всех сил.", name),
				BottomButtonText = string.format("%s не выдерживает.", name),
				Resolution = function(topButton)
					if topButton then
						CAdjustBreathMax(id, -50)
						CResolveEvent(string.format("[%s: -Энергия] Скайрайдеру удаётся выровнять машину, но %s к этому моменту бледнее призрака. Невероятным усилием воли содержимое желудка удаётся удержать внутри.", name, name))
					else
						for k,v in pairs(foundMercs) do
							if v == id then
								CAdjustMorale(id, -15)
								CAdjustBreathMax(id, -25)
							else
								CAdjustMorale(v, 5)
							end
						end

						CResolveEvent(string.format("[%s: -Энергия, -Боевой дух, Остальные: +Боевой дух] Несмотря на все старания, %s не сдерживается. Достаётся всему вокруг, особенно собственной одежде. Остальные наёмники от души хохочут над бедолагой.", name, name))
					end
				end
			}
		end
	},
	[9] = -- lost on foot
	{
		INIT = function(mercList)
			local foundMercs = {}
			local count = 0
			for k,v in pairs(mercList) do
				result = CCheckForTravelOnFoot(v)
				if result then
					foundMercs[k] = v
					count = count + 1
				end
			end

			-- if nobody's walking around, do something else
			if count == 0 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			name,id = GetRandomMerc(foundMercs)
			x, y, z = CGetCoordinates(id)

			mercsOnFoot = GetAllMercsInSector(mercList, x, y, z)
			sectorIdString = CGetSectorIDString(x, y, z)

			return {
				BodyText = string.format("[%s] До отряда постепенно доходит, что в поисках короткого пути они свернули с дороги и, похоже, заблудились. Можно попробовать вернуться по своим следам, а вдруг впереди и правда срезка?", sectorIdString),
				TopButtonText = "Идти вперёд.",
				BottomButtonText = "Попытаться вернуться назад.",
				Resolution = function(topButton)
					result, skillName, skillId = CCheckForSkill(SKILLS.SURVIVAL, x, y, z)

					if topButton then
						if result then
							for k,v in pairs(mercsOnFoot) do
								CAdjustBreathMax(v, -15)
							end

							CResolveEvent(string.format("[ВЫЖИВАНИЕ][Все: -Энергия] Никакой срезкой тут и не пахнет, но %s всё же выводит отряд на знакомую местность. Прогулка изрядно вымотала всех бойцов.", skillName))
						else
							lostTime = math.random(3,5)
							for k,v in pairs(mercsOnFoot) do
								CSendMercOnMiniEvent(v, lostTime)
							end

							CResolveEvent(string.format("[ОТРЯД НЕДОСТУПЕН] Твёрдо веря в короткий путь, отряд шагает дальше. Спустя какое-то время становится ясно: они окончательно заблудились. Выход обратно займёт несколько часов."))
						end
					else
						if result then
							CResolveEvent(string.format("[ВЫЖИВАНИЕ][Без эффекта] %s уверенно выводит отряд обратно по собственным следам почти без потери времени.", name))
						else
							for k,v in pairs(mercsOnFoot) do
								CAdjustBreathMax(v, -20)
								CAdjustMorale(v, -5)
							end

							CResolveEvent("[Все: -Энергия, -Боевой дух] Поиски обратной дороги превращаются в долгую и изнурительную эпопею. Когда отряд наконец выходит к знакомым местам, все вымотаны и злы как черти.")
						end
					end
				end
			}
		end
	},
	[10] = -- fisticuffs
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			count = 0
			for k,v in pairs(mercs) do
				count = count + 1
			end

			-- we need 2 combatants and at least one observer
			if count <= 3 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			fighters = Get2RandomMercs(mercs)

			for i=1,2 do
				result, _, __ = CCheckForSkill(fighters[1].Id, SKILLS.HAND_TO_HAND)

				if result then
					fighters[i].CombatStrength = 25
				else
					fighters[i].CombatStrength = 0
				end

				result, _ = CGetHealth(fighters[i].Id)
				fighters[i].CombatStrength = fighters[i].CombatStrength + result

				result = CGetStat(STATS.STRENGTH, sector.X, sector.Y, sector.Z, fighters[i].Id)
				fighters[i].CombatStrength = fighters[i].CombatStrength + result

				result = CGetStat(STATS.DEXTERITY, sector.X, sector.Y, sector.Z, fighters[i].Id)
				fighters[i].CombatStrength = fighters[i].CombatStrength + result

				result = CGetStat(STATS.AGILITY, sector.X, sector.Y, sector.Z, fighters[i].Id)
				fighters[i].CombatStrength = fighters[i].CombatStrength + result

				fighters[i].CombatStrength = fighters[i].CombatStrength + math.random(0,10) 
			end

			return {
				BodyText = string.format("[%s] Мелкая придирка мгновенно перерастает в ожесточённый спор, и вот уже %s и %s стоят грудь в грудь, оря друг на друга. Похоже, никто из них уступать не намерен.", sectorIdString, fighters[1].Name, fighters[2].Name),
				TopButtonText = "Пусть подерутся.",
				BottomButtonText = "Поднять ставки: $5000 победителю.",
				Resolution = function(topButton)
					if topButton then
						CApplyDamage(fighters[1].Id, math.random(10,20))
						CApplyDamage(fighters[2].Id, math.random(10,20))
						CResolveEvent(string.format("[%s, %s: -Здоровье] Выходит знатная потасовка, позволившая обоим выпустить пар. В итоге оба в синяках и ссадинах, зато заметно спокойнее.", fighters[1].Name, fighters[2].Name))
					else
						CAddMoneyToPlayerAccount(-5000)
						winnerIndex = 1
						loserIndex = 2
						if fighters[1].CombatStrength < fighters[2].CombatStrength then
							winnerIndex = 2
							loserIndex = 1
						end

						CApplyDamage(fighters[1].Id, math.random(20,40))
						CApplyDamage(fighters[2].Id, math.random(20,40))
						CAdjustMorale(fighters[winnerIndex].Id, 15)
						CAdjustStat(fighters[1].Id, STATS.STRENGTH, 1)
						CAdjustStat(fighters[1].Id, STATS.AGILITY, 1)
						CAdjustStat(fighters[2].Id, STATS.STRENGTH, 1)
						CAdjustStat(fighters[2].Id, STATS.AGILITY, 1)
						CScreenMsg(string.format("Выплачено $5000 бойцу %s за победу в драке.", fighters[winnerIndex].Name))

						CResolveEvent(string.format("[-$5000][%s: -Здоровье, +СИЛ, +ЛОВ, +Боевой дух, %s: -Здоровье, +СИЛ, +ЛОВ] Перспектива сорвать куш отменяет любые правила. Драка выходит жёсткой. %s и %s выкладываются на полную, и побеждает %s.", fighters[winnerIndex].Name, fighters[loserIndex].Name, fighters[1].Name, fighters[2].Name, fighters[winnerIndex].Name))
					end
				end
			}
		end
	},
	[11] = -- stalking bloodcats
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Вдалеке отряд замечает стаю кровокотов, выслеживающую большую группу мирных жителей. Хоть людей и много, хищники наверняка растерзают нескольких, прежде чем разбегутся или люди спасутся.", sectorIdString),
				TopButtonText = "Попытаться предупредить гражданских.",
				BottomButtonText = "Тут уже ничего не поделаешь.",
				Resolution = function(topButton)
					if topButton then
						bestMrk = 0 
						bestMrkName = ""
						bestMrkId = -1
						for name, id in pairs(mercs) do
							mrk, _, __ = CGetStat(STATS.MARKSMANSHIP, id)
							skill, _, __ = CCheckForSkill(SKILLS.MARKSMAN, id)
							if skill == true then
								mrk = mrk + 10
							end
							
							if mrk > bestMrk then
								bestMrk = mrk
								bestMrkName = name
								bestMrkId = id
							end
						end

						if bestMrk > 95 then
							CAdjustStat(bestMrkId, STATS.MARKSMANSHIP, 1)
							CResolveEvent(string.format("[Успех: МЕТКОСТЬ][%s: +МЕТ] %s прицеливается и спускает курок. Мгновение спустя вожак кровокотов падает с простреленной головой. Выстрел предупреждает людей и пугает стаю — толпа в панике спасается бегством.", bestMrkName, bestMrkName))
						else
							for name, id in pairs(mercs) do
								CAdjustMorale(id, -10)
							end
							CResolveEvent("[Провал][-Боевой дух] Отряд изо всех сил пытается предупредить людей — палит в воздух, кричит, машет руками — но слишком поздно. Кровокоты атакуют молниеносно и утаскивают нескольких бедолаг в заросли.")
						end
					else
						for name, id in pairs(mercs) do
							CAdjustMorale(id, -10)
						end
						CResolveEvent("[-Боевой дух] Отряд беспомощно наблюдает, как хищники внезапно бросаются на толпу и утаскивают нескольких человек. Сегодня кровокоты поужинают на славу.")
					end
				end
			}
		end
	},
	[12] = -- rebels call, opportunity to learn DEPUTY or RADIO_OPERATOR
	{
		INIT = function(mercList)
			progress = CGetProgress()
			if progress < 20 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			count = 0
			potentials = {}
			for k, v in pairs(mercList) do
				skills = CGetSkills(v)

				valid = true
				for _, skillId in pairs(skills) do
					if skillId == SKILLS.RADIO_OPERATOR or skillId == SKILLS.DEPUTY then
						valid = false
						break
					end
				end

				if valid then
					potentials[k] = v
					count = count + 1
				end
			end

			if count < 1 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			rand = math.random(count)

			iter = 1
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(potentials) do
				if iter == rand then
					selectedName = name
					selectedProfileId = id
					break
				end

				iter = iter + 1
			end

			if selectedProfileId == -1 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			return {
				BodyText = string.format("Повстанцы присылают запрос на более серьёзную и длительную поддержку. Им нужен именно %s, и никто другой. Похоже, речь идёт о координации вылазок, и операция займёт несколько дней.", selectedName),
				TopButtonText = string.format("Согласиться. Отправить %s.", selectedName),
				BottomButtonText = string.format("Отказать. Сейчас нельзя отпустить %s.", selectedName),
				Resolution = function(topButton)
					if topButton then
						hours = math.random(168, 240)
						CSendMercOnMiniEvent(selectedProfileId, 65535)
						CResolveEvent(string.format("[%s: НЕДОСТУПЕН] %s отправляется на базу повстанцев. Неизвестно, когда вернётся, но будем надеяться, оно того стоит.", selectedName, selectedName), 1, hours)
						CScreenMsg(string.format("%s временно отбыл к повстанцам и вернётся примерно через неделю.", selectedName))
					else
						CResolveEvent("[Без эффекта] Повстанцам придётся пока справляться без вашей прямой помощи. Как-нибудь в другой раз.")
					end
				end
			}
		end
	},
	[13] = -- send a merc to San Mona in 24 hours
	{
		INIT = function(mercList)
			CScreenMsg("Неизвестный контакт просит о встрече в Сан-Моне через 24 часа!")
			return {
				BodyText = "Прохожий случайно задевает одного из ваших наёмников и незаметно суёт ему в руку скомканную записку. Бросив многозначительный взгляд, он тут же уходит. В записке сказано: «Есть кое-что для вас. Встретимся в Сан-Моне через 24 часа. Не ищите меня, я сам вас найду».",
				TopButtonText = "Alright...",
				BottomButtonText = "Hmm...",
				Resolution = function(topButton)
					CResolveEvent("Записка получена. Идти на встречу или нет — решать вам.", 2, 24)
				end
			}
		end
	},
	[14] = -- bandits
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)
			count = 0
			for k, v in pairs(mercs) do
				count = count + 1
			end

			return {
				BodyText = string.format("[%s] Одинокий путник идёт навстречу отряду. Поравнявшись, он останавливается: «Не найдётся ли немного денег? Вернее, много денег». В тот же миг из укрытий вылезает целая толпа бандитов с оружием наперевес. «Как насчёт щедрости? Скажем, по тысяче с носа?» Позиция у вашего отряда крайне невыгодная.", sectorIdString),
				TopButtonText = "Заплатить бандитам.",
				BottomButtonText = "Прорываться с боем.",
				Resolution = function(topButton)
					if topButton then
						payment = count * 1000
						CAddMoneyToPlayerAccount(-payment, true)
						CScreenMsg(string.format("Заплачено $%d бандитам.", payment))
						CResolveEvent(string.format("[-$%d] «Ну что ж, спасибо, добрые люди! Приятно было поболтать. Удачного дня!» — ухмыляется главарь, пока ваши наёмники уходят, а банда скрывается в противоположном направлении.", payment))
					else
						for name, id in pairs(mercs) do
							CApplyDamage(id, math.random(25,40))
						end
						CResolveEvent("[Все: -Здоровье] Отряд мгновенно открывает огонь, бандиты отвечают тем же. Впрочем, стволы у них ржавые, а выучка никудышная, так что засада оказывается не такой уж грозной. Теперь понятно, на что им нужны были деньги.")
					end
				end
			}
		end
	},
	[15] = -- POWs
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			count = 0
			for k, v in pairs(mercs) do
				count = count + 1
			end

			return {
				BodyText = string.format("[%s] Вдали от проторенных дорог отряд натыкается на вражеских солдат, конвоирующих закованных пленных. Солдаты явно не узнают ваших бойцов. «Назад! — рявкает один. — Мы ведём опасных преступников». В этот миг двое пленных срываются с места и ныряют в высокую траву.", sectorIdString),
				TopButtonText = "Помочь освободить остальных пленных.",
				BottomButtonText = "Не вмешиваться. Пусть солдаты ловят беглецов.",
				Resolution = function(topButton)
					if topButton then
						if count >= math.random(6) then
							for name, id in pairs(mercs) do
								CAdjustStat(id, STATS.AGILITY, 1)
							end
							CResolveEvent("[Успех][Все: +ЛОВ] Пока солдаты отвлеклись на беглецов, отряд стремительно бросается к остальным пленным и освобождает их. В поднявшейся суматохе почти всем удаётся скрыться, а наёмники отступают.")
						else
							for name, id in pairs(mercs) do
								CApplyDamage(id, math.random(20,30))
							end
							CResolveEvent("[Провал][Все: -Здоровье] Невезение и нехватка людей не позволяют освободить остальных пленных. Отряду приходится спешно отступать и зализывать раны.")
						end
					else
						CResolveEvent("[Без эффекта] Отряд отходит в сторону, не желая ввязываться в чужую разборку. Бойцы уходят, так и не узнав судьбу беглецов.")
					end
				end
			}
		end
	},
	[16] = -- road obstruction, fallen trees
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			valid = false
			mercInVehicleId = -1
			for name, id in pairs(mercs) do
				if CCheckForTravel(id) == true then
					assignmentResult, assignmentName, assignmentId = CCheckForAssignment(ASSIGNMENTS.VEHICLE, sector.X, sector.Y, sector.Z)
					if assignmentResult == true then
						valid = true
						mercInVehicleId = id
						break
					end
				end
			end

			if valid == false then
				return Events[math.random(#Events)].INIT(mercList)
			end

			return {
				BodyText = string.format("[%s] Двигаясь по узкой дороге, отряд внезапно упирается в огромный завал из поваленных деревьев. Лежат они как-то подозрительно ровно, и у наёмников возникает нехорошее предчувствие.", sectorIdString),
				TopButtonText = "Расчистить дорогу.",
				BottomButtonText = "Найти объезд.",
				Resolution = function(topButton)
					if topButton then
						demo, demoName, demoId = CCheckForSkill(SKILLS.DEMOLITIONS, sector.X, sector.Y, sector.Z)
						bodybuilder, bbName, bbId = CCheckForSkill(SKILLS.BODYBUILDING, sector.X, sector.Y, sector.Z)

						if demo == true then
							CAdjustStat(demoId, STATS.EXPLOSIVE, 1)
							CResolveEvent(string.format("[Успех: ВЗРЫВНИК][%s: +ОПТ] Вручную эти брёвна не сдвинуть, но с помощью взрывчатки завал разлетается в щепки за считанные секунды.", demoName))
						elseif bodybuilder == true then
							for name, id in pairs(mercs) do
								CAdjustStat(id, STATS.STRENGTH, 1)
								CAdjustBreathMax(id, -20)
							end
							CAdjustStat(bbId, STATS.LEADERSHIP, 1)
							CResolveEvent(string.format("[Успех: АТЛЕТИКА][Все: +СИЛ, -Энергия][%s: +ЛИД] Никакой засады нет, но легче от этого не становится. Работа тяжёлая, однако %s умело организует процесс, облегчая труд остальным.", bbName, bbName))
						else
							for name, id in pairs(mercs) do
								CAdjustStat(id, STATS.STRENGTH, 1)
								CAdjustBreathMax(id, -50)
							end
							CResolveEvent("[Все: +СИЛ, -Энергия] Засады за завалом не оказалось, но брёвна сами себя не растащат. Работа выдаётся тяжёлой и изматывающей.")
						end
					else
						result, vehicleName = CAdjustVehicleFuel(mercInVehicleId, -15)
						CResolveEvent(string.format("[%s: -Топливо] Отряд пытается объехать препятствие. Объезд в итоге находится, но крюк выходит солидный. Стоит задуматься о дозаправке раньше плана.", vehicleName))
					end
				end
			}
		end
	},
	[17] = -- skirmish
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Неподалёку слышны отчётливые звуки перестрелки. Подойдя ближе, отряд видит солдат Королевы, прижавших небольшую группу повстанцев. Повстанцы в меньшинстве и явно проигрывают — без помощи их перебьют через пару минут.", sectorIdString),
				TopButtonText = "Немедленно вступить в бой на стороне повстанцев.",
				BottomButtonText = "Выждать удачный момент для удара.",
				Resolution = function(topButton)
					if topButton then
						dep, depName, depId = CCheckForSkill(SKILLS.DEPUTY, sector.X, sector.Y, sector.Z)

						if dep == true then
							CCreateMilitia(math.random(3,5), math.random(0,3), 0, sector.X, sector.Y)
							CResolveEvent(string.format("[Успех: ОФИЦЕР][+Ополчение] Ход боя мгновенно меняется, как только %s берёт командование на себя. Солдат обращают в бегство, а выжившие повстанцы переходят под ваше начало.", depName))
						else
							for name, id in pairs(mercs) do
								CApplyDamage(id, math.random(20,25))
							end
							CResolveEvent("[Провал][Все: -Здоровье] Отряд бросается на выручку, но солдаты успевают добить зажатых повстанцев, пока основные силы связывают боем ваших наёмников. Врага удаётся отбросить, но спасать уже некого.")
						end
					else
						for name, id in pairs(mercs) do
							CApplyDamage(id, math.random(15))
						end
						CResolveEvent(string.format("[Все: -Здоровье] Отряд выжидает идеального момента, но он наступает слишком поздно. Повстанцы перебиты, и ваши бойцы открывают огонь, когда солдаты уже мародёрствуют. Застигнутые врасплох враги падают почти без сопротивления."))
					end
				end
			}
		end
	},
	[18] = -- passing group
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Отряд делает привал в укромном месте. Вокруг царит тишина и покой, но вдруг издалека доносятся голоса, становящиеся всё громче. Непонятно, знают ли приближающиеся о вашем присутствии.", sectorIdString),
				TopButtonText = "Незаметно подкрасться и разведать.",
				BottomButtonText = "Подождать и посмотреть, что будет.",
				Resolution = function(topButton)
					if topButton then
						stealth, stealthName, stealthId = CCheckForSkill(SKILLS.STEALTHY, sector.X, sector.Y, sector.Z)
						if stealth == true then
							CResolveEvent(string.format("[Успех: СКРЫТНОСТЬ] Навыки скрытности %s позволяют остаться незамеченным для крупной шайки бандитов. Те проходят мимо, ничего не заподозрив.", stealthName))
						else
							for name, id in pairs(mercs) do
								CApplyDamage(id, math.random(20,30))
							end
							CResolveEvent("[Провал][Все: -Здоровье] Бойцы пытаются затаиться, но предательски хрустнувшая ветка выдаёт отряд как раз в момент прохода бандитов. Начинается сумбурная перестрелка, после которой бандиты бегут.")
						end
					else
						covops, covopsName, covopsId = CCheckForSkill(SKILLS.COVERT_OPS, sector.X, sector.Y, sector.Z)
						if covops == true then
							CAdjustStat(covopsId, STATS.WISDOM, 1)
							CResolveEvent(string.format("[ТАЙНЫЕ ОПЕРАЦИИ][%s: +МДР] Из кустов выходят солдаты. %s мгновенно убеждает их, что отряд — это охотники, нанятые фермерами для отстрела дичи. Поболтав пару минут, солдаты уходят.", covopsName, covopsName))
						else
							for name, id in pairs(mercs) do
								CAdjustBreathMax(id, -20)
							end
							CResolveEvent("[Все: -Энергия] Из кустов выходят солдаты, но отряд уже наготове. Быстро разобравшись с дозором, наёмники поспешно сворачиваются и уходят, пока на шум не сбежались остальные.")
						end
					end
				end
			}
		end
	},
	[19] = -- diseased farmers
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Отряд окружают несколько человек в тяжёлых плащах. Один выступает вперёд и откидывает капюшон — его лицо покрыто язвами. «Приветствую, — сипит он. — Как видите, мы тяжело больны и умоляем дать денег на лечение в Камбрии». При движении под плащом мелькает пистолет. «Отказ не принимается».", sectorIdString),
				TopButtonText = "Дать им денег.",
				BottomButtonText = "Refuse.",
				Resolution = function(topButton)
					if topButton then
						CAddMoneyToPlayerAccount(-10000, true)
						CScreenMsg("Заплачено $10000 группе больных фермеров.")
						CResolveEvent("[-$10000] Сначала предлагают мелочь, но толпа требует больше. Наёмники быстро соглашаются, лишь бы скорее уйти от заразных оборванцев. В конце концов, деньги-то ваши, а не их. Довольные нищие уходят.")
					else
						doc, docName, docId = CCheckForSkill(SKILLS.PARAMEDIC, sector.X, sector.Y, sector.Z)
						if doc == true then
							CAdjustStat(docId, STATS.MEDICAL, 2)
							CResolveEvent(string.format("[МЕДИК][%s: +МЕД] Наёмники отказываются платить. Прежде чем обстановка накаляется, %s предлагает осмотреть больных и оказать помощь на месте. Быстрый осмотр и перевязка успокаивают группу, и они уходят.", docName, docName))
						else
							for name, id in pairs(mercs) do
								CAdjustBreathMax(id, -20)
								CAdjustStat(id, STATS.STRENGTH, -3)
								CAdjustStat(id, STATS.DEXTERITY, -3)
								CAdjustStat(id, STATS.AGILITY, -3)
							end
							CResolveEvent("[Все: -Энергия, -СИЛ, -ЛОВ, -ПДВ] Получив отказ, оборванцы подходят вплотную и лезут в драку. Отряд разгоняет наглецов, но после тесного контакта бойцы чувствуют лёгкое недомогание.")
						end
					end
				end
			}
		end
	},
	[20] = -- white birds
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Наёмники спокойно идут по своим делам, как вдруг над головами пролетает огромная стая белых птиц. Летят они на идеальной дистанции для тренировки меткости.", sectorIdString),
				TopButtonText = "Пострелять по птицам.",
				BottomButtonText = "Не трогать птиц.",
				Resolution = function(topButton)
					if topButton then
						for name, id in pairs(mercs) do
							CAdjustStat(id, STATS.MARKSMANSHIP, 1)
						end
						CResolveEvent("[Все: +МЕТ] Отряд с энтузиазмом устраивает спонтанный тир. Гремит стрельба, перья и тушки сыплются с неба — отличная разминка и море веселья.")
					else
						CResolveEvent("Выстрелы непростые, а толку мало. Бойцы отводят взгляд от неба и продолжают путь.")
					end
				end
			}
		end
	},
	[21] = -- black birds
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Наёмники спокойно идут по своим делам, как вдруг над головами пролетает огромная стая чёрных птиц. Летят они на идеальной дистанции для тренировки меткости.", sectorIdString),
				TopButtonText = "Пострелять по птицам.",
				BottomButtonText = "Не трогать птиц.",
				Resolution = function(topButton)
					if topButton then
						for name, id in pairs(mercs) do
							CAdjustStat(id, STATS.STRENGTH, -7)
							CAdjustStat(id, STATS.DEXTERITY, -7)
							CAdjustStat(id, STATS.AGILITY, -7)
						end
						CResolveEvent("[Все: -СИЛ, -ЛОВ, -ПДВ] После первых же выстрелов бойцы замечают неладное: птицы гораздо крупнее и злее, чем казалось, и теперь вы привлекли их внимание. Стая падальщиков пикирует на отряд, атакуя смрадными клювами и когтями. Наёмники спасаются бегством под кроны деревьев.")
					else
						CResolveEvent("Выстрелы непростые, а толку мало. Бойцы отводят взгляд от неба и продолжают путь.")
					end
				end
			}
		end
	},
	[22] = -- charging bloodcat
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Пробираясь через перелесок, отряд нос к носу сталкивается с огромным кровокотом, несущимся прямо на них. Подошли слишком близко к логову? Или к свежей добыче? Ясно одно — зверь в бешенстве, а времени почти нет.", sectorIdString),
				TopButtonText = "Попытаться успокоить кровокота.",
				BottomButtonText = "Застрелить кровокота.",
				Resolution = function(topButton)
					if topButton then
						for name, id in pairs(mercs) do
							CAdjustStat(id, STATS.STRENGTH, -5)
							CAdjustStat(id, STATS.DEXTERITY, -5)
							CAdjustStat(id, STATS.AGILITY, -5)
						end
						CResolveEvent("[Все: -СИЛ, -ЛОВ, -ПДВ] Уже через секунду становится ясно, что идея была чудовищной. Свирепый зверь успевает серьёзно порвать бойцов, прежде чем те хватаются за стволы и приканчивают его.")
					else
						CResolveEvent("[Без эффекта] Наёмники молниеносно вскидывают оружие навстречу несущемуся зверю. Короткая очередь сваливает кровокота замертво прямо к их ногам.")
					end
				end
			}
		end
	},
	[23] = -- weak bandits
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] С холма с воплями на отряд несётся шайка бандитов. Но, разглядев ваших бойцов, налётчики один за другим тормозят. Переглянувшись, они понимают, что добыча не по зубам, и разворачиваются обратно за холм.", sectorIdString),
				TopButtonText = "Догнать и перебить их.",
				BottomButtonText = "Проследить за ними.",
				Resolution = function(topButton)
					if topButton then
						for name, id in pairs(mercs) do
							CAdjustStat(id, STATS.AGILITY, 1)
						end
						CResolveEvent("[Все: +ПДВ] Ваши наёмники сходу бросаются на холм и открывают огонь. Юные бандиты не чета профи и быстро отправляются к праотцам.")
					else
						scout, scoutName, scoutId = CCheckForSkill(SKILLS.SCOUTING, sector.X, sector.Y, sector.Z)
						if scout == true then
							CAddMoneyToPlayerAccount(5000)
							CScreenMsg("Добыто $5000 из тайника бандитов.")
							CResolveEvent(string.format("[Успех: РАЗВЕДЧИК][+$5000] На том склоне укрытий мало, и %s легко отслеживает отход бандитов до их лагеря. Обойдя с фланга, отряд берёт на мушку шайку, состоящую сплошь из юнцов. Те мгновенно бросают стволы и разбегаются в город, оставив всю добычу.", scoutName))
						else
							CResolveEvent("[Провал][Без эффекта] Отряд крадётся на вершину холма, выслеживая уходящих бандитов. Но те замечают хвост, бросают оружие и врассыпную исчезают. Поймать их не вышло, но в ближайшее время они вряд ли кому-то ещё досадят.")
						end
					end
				end
			}
		end
	},
	[24] = -- forked path
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Отряд выходит к развилке. Одна тропа широкая и чистая, вторая заросла колючим кустарником и лианами. Оба пути ведут в нужную сторону, но место какое-то жутковатое — будто кто-то наблюдает из чащи. Нужно выбирать.", sectorIdString),
				TopButtonText = "Идти по чистой тропе.",
				BottomButtonText = "Идти через заросли.",
				Resolution = function(topButton)
					if topButton then
						CResolveEvent("[Без эффекта] Бойцы идут по чистой тропе, держа палец на спусковом крючке. Напряжение зашкаливает, но вокруг ни души — просто показалось.")
					else
						for name, id in pairs(mercs) do
							CAdjustStat(id, STATS.STRENGTH, -5)
							CAdjustStat(id, STATS.AGILITY, -5)
						end
						CResolveEvent("[Все: -СИЛ, -ПДВ] Пробираться через заросли, как и ожидалось, то ещё удовольствие. Колючки со странным едким соком оставляют кучу царапин. Выбравшись на волю, отряд чувствует лёгкое отравление.")
					end
				end
			}
		end
	},
	[25] = -- soldier attack
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Клубы пыли вдалеке оборачиваются отрядом вражеских солдат, бегущих прямо на вас. Наёмники готовятся к бою, но замечают силуэты на гребне соседнего холма — кто-то отчаянно машет, приказывая залечь в укрытие.", sectorIdString),
				TopButtonText = "Укрыться.",
				BottomButtonText = "Атаковать солдат.",
				Resolution = function(topButton)
					if topButton then
						CCreateMilitia(math.random(5,10), math.random(3,5), math.random(0,3), sector.X, sector.Y)
						CResolveEvent("[+Ополчение] Ваши бойцы ныряют в укрытия за миг до того, как фигуры на холме открывают фланговый огонь по солдатам. Враги в панике бегут. Повстанцы спускаются с холма, приветствуют отряд и просятся в ополчение под ваше командование.")
					else
						for name, id in pairs(mercs) do
							CApplyDamage(id, math.random(10,20))
						end
						CResolveEvent("[Все: -Здоровье] Ваши наёмники бросаются в атаку одновременно с залпом повстанцев с холма. В пыли и дыму союзники не отличают своих от чужих и лупят по всем подряд. Когда бой стихает, повстанцы виновато спускаются: «Простите. Мы просто хотели помочь».")
					end
				end
			}
		end
	},
	[26] = -- go to a pub
	{
		INIT = function(mercList)
			progress = CGetProgress()
			if progress < 25 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			return {
				BodyText = "Похоже, пора дать наёмникам передышку. Пара стаканчиков в одном из баров Арулько отлично поднимет боевой дух. Прикажите им собраться там через...",
				TopButtonText = "... 12 часов.",
				BottomButtonText = "... 24 часа.",
				Resolution = function(topButton)
					if topButton then
						CResolveEvent("Вы передаёте приказ всем: выпивка за ваш счёт. Сбор через 12 часов.", 3, 12)
					else
						CResolveEvent("Вы передаёте приказ всем: выпивка за ваш счёт. Сбор через 24 часа.", 3, 24)
					end
				end
			}
		end
	},
	[27] = -- vase
	{
		INIT = function(mercList)
			mercs = GetMercsInTown(mercList)

			count = 0
			for k,v in pairs(mercs) do
				count = count + 1
			end

			if count == 0 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			mercs, sector = GetAllMercsInRandomSector(mercs)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Проходя по городу, отряд видит пожилого мужчину, с трудом выносящего из дома огромную изысканную вазу. Пот льёт с него градом, ноги подкашиваются — хрупкая реликвия вот-вот выскользнет из рук.", sectorIdString),
				TopButtonText = "Попытаться поймать вазу.",
				BottomButtonText = "Смотреть, как ваза падает.",
				Resolution = function(topButton)
					if topButton then
						ath, athName, athId = CCheckForSkill(SKILLS.ATHLETICS, sector.X, sector.Y, sector.Z)
						if ath == true then
							CAddMoneyToPlayerAccount(1000)
							CScreenMsg("Получено $1000 за доставку вазы.")
							CResolveEvent(string.format("[Успех: АТЛЕТИКА][+$1000] %s срывается с места и в прыжке подхватывает вазу, спасая шедевр. Старик счастлив и щедро платит отряду за доставку вазы через весь город.", athName))
						else
							CAddMoneyToPlayerAccount(-5000, true)
							CScreenMsg("Выплачено $5000 за разбитую вазу.")
							CResolveEvent("[Провал][-$5000] Отряд бросается на помощь, но бойцы путаются в ногах прямо перед стариком. Ваза летит на мостовую и разлетается вдребезги. Дед в ярости требует компенсацию, и наёмники платят ему сполна.")
						end
					else
						CResolveEvent("[Без эффекта] Отряд беспомощно наблюдает, как ваза выскальзывает из рук старика и разлетается на сотни осколков. Дед в отчаянии, но наёмники лишь сочувственно кивают и идут дальше, оставляя его с уборкой.")
					end
				end
			}
		end
	},
	[28] = -- guard duty
	{
		INIT = function(mercList)
			mercs = GetMercsInTown(mercList)

			count = 0
			for k,v in pairs(mercs) do
				count = count + 1
			end

			if count == 0 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			mercs, sector = GetAllMercsInRandomSector(mercs)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] На привале к отряду подходит торговец с приторной улыбкой. «Вы ведь те самые славные наёмники? — начинает он. — У меня есть дельце. Нужно посторожить кое-какой товар пару часов. Ничего сложного. Могу на вас рассчитывать?»", sectorIdString),
				TopButtonText = "Согласиться посторожить товар.",
				BottomButtonText = "Decline.",
				Resolution = function(topButton)
					if topButton then
						hours = math.random(8,12)
						for name, id in pairs(mercs) do
							CSendMercOnMiniEvent(id, hours)
						end
						CAddMoneyToPlayerAccount(7500)
						CScreenMsg("Получено $7500 за охрану груза.")
						CResolveEvent("[ОТРЯД НЕДОСТУПЕН][+$7500] «Отлично! Вернусь, как только закрою сделку. Часа через два». Отряд отправляется на неприметный склад стеречь тяжёлые ящики. Кроме пары любопытных мальчишек, никто не беспокоил.")
					else
						CResolveEvent("[Без эффекта] У вас есть дела поважнее. Торговец озадаченно хмурится, но уходит ни с чем.")
					end
				end
			}
		end
	},
	[29] = -- kids
	{
		INIT = function(mercList)
			mercs = GetMercsInTown(mercList)

			count = 0
			for k,v in pairs(mercs) do
				count = count + 1
			end

			if count == 0 then
				return Events[math.random(#Events)].INIT(mercList)
			end

			mercs, sector = GetAllMercsInRandomSector(mercs)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)
			townId, townName = CGetTownId(sector.X, sector.Y)

			return {
				BodyText = string.format("[%s] К отряду подбегает восторженный паренёк. «Эй, вы же знаменитости! — сияет он. — Мой друг только о вас и твердит! Пойдёмте с нами, расскажете байки о своих подвигах? Ну пожалуйста!»", sectorIdString),
				TopButtonText = "Пойти с пареньком.",
				BottomButtonText = "Сказать, что он обознался.",
				Resolution = function(topButton)
					if topButton then
						CAddTownLoyalty(townId, 2500)
						CResolveEvent(string.format("[%s: +Лояльность] Паренёк ведёт отряд к стайке друзей на центральной площади. Ребятня не унимается, засыпая наёмников вопросами об их приключениях. Наконец, наслушавшись историй, детвора довольная разбегается.", townName))
					else
						CResolveEvent("[Без эффекта] Наёмники мягко осаживают паренька, говоря, что он перепутал их с другим отрядом. Мальчишка уходит с разбитым сердцем.")
					end
				end
			}
		end
	},
	[30] = -- broken down car
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] Отряд встречает одного из немногих уцелевших водителей в Арулько. Мужик стоит перед машиной с открытым капотом и задумчиво чешет затылок. Похоже, без помощи он не уедет.", sectorIdString),
				TopButtonText = "Остановиться и помочь.",
				BottomButtonText = "Ехать дальше.",
				Resolution = function(topButton)
					if topButton then
						tech, techName, techId = CCheckForSkill(SKILLS.TECHNICIAN, sector.X, sector.Y, sector.Z)
						if tech == true then
							CAdjustStat(techId, STATS.MECHANICAL, 1)
							CAddIntel(20)
							CResolveEvent(string.format("[Успех: ТЕХНИК][%s: +МЕХ][+Разведданные] Заглянув под капот, %s в два счёта находит поломку и чинит мотор. Водитель безмерно благодарен и, поскольку много колесит по стране, делится свежими данными о перемещениях врага.", techName, techName))
						else
							CResolveEvent("[Провал][Без эффекта] Как ни старались, никто в отряде не смог разобраться в поломке. Мужик всё равно благодарит за попытку.")
						end
					else
						CResolveEvent("[Без эффекта] У вас нет ни времени, ни нужных рук. Будем надеяться, мужик как-нибудь сам разберётся.")
					end
				end
			}
		end
	},
	[31] = -- covert ops
	{
		INIT = function(mercList)
			covops, covopsName, covopsId = CCheckForSkill(SKILLS.COVERT_OPS)

			if covops == false then
				return Events[math.random(#Events)].INIT(mercList)
			end

			return {
				BodyText = string.format("Появилась возможность проникнуть на объект в Медуне. Будучи спецом по тайным операциям, %s вызывается на задание. Целей сейчас несколько, но со временем окно возможностей сузится.", covopsName),
				TopButtonText = string.format("Отправить %s.", covopsName),
				BottomButtonText = "Decline.",
				Resolution = function(topButton)
					if topButton then
						CSendMercOnMiniEvent(covopsId, 65535)
						CScreenMsg(string.format("%s выдвигается в сторону Медуны.", covopsName))
						CResolveEvent(string.format("[%s: НЕДОСТУПЕН] %s начинает подготовку к заброске в Медуну и выйдет на связь через пару дней.", covopsName, covopsName), 4, 48)
					else
						CResolveEvent("[Без эффекта] Сейчас нельзя отпускать оперативника. Вы отказываетесь от операции.")
					end
				end
			}
		end
	},

	[999] =
	{
		INIT = function(mercList)
			mercs, sector = GetAllMercsInRandomSector(mercList)
			sectorIdString = CGetSectorIDString(sector.X, sector.Y, sector.Z)

			return {
				BodyText = string.format("[%s] ", sectorIdString),
				TopButtonText = "",
				BottomButtonText = "",
				Resolution = function(topButton)
					if topButton then
						CResolveEvent("")
					else
						CResolveEvent("")
					end
				end
			}
		end
	}
}

HiddenEvents =
{
	-- note that 0 is not a valid index!
	[1] = -- chain from Event 12
	{
		INIT = function(mercList)
			-- the occupied merc is the one with a super high mini event timer
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Повстанцы завершают операцию без вашего бойца. Куда и когда пропал наёмник — остаётся загадкой.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] Без вашего специалиста повстанцы понесли более тяжёлые потери, но всё же выполнили большую часть задуманного.")
					end
				}
			end
			
			return {
				BodyText = string.format("Повстанцы тщательно спланировали серию одновременных налётов. За последние дни %s прошёл спецподготовку под конкретную роль, а именно...", selectedName),
				TopButtonText = "... координировать группы по рации.",
				BottomButtonText = "... возглавить одну из ударных групп.",
				Resolution = function(topButton)
					CSetMercCoordinates(selectedProfileId, 10, 1, 0)
					CSendMercOnMiniEvent(selectedProfileId, 1)
					CAddIntel(100)

					if topButton then
						CAddSkill(selectedProfileId, SKILLS.RADIO_OPERATOR)
						CAdjustStat(selectedProfileId, STATS.WISDOM, 2)
						CScreenMsg(string.format("%s изучил новый навык: Радист", selectedName))
						CResolveEvent(string.format("[%s: получен навык «Радист», +МДР][+Разведданные] %s возвращается с базы повстанцев и будет готов к заданиям примерно через час.", selectedName, selectedName))
					else
						CAddSkill(selectedProfileId, SKILLS.DEPUTY)
						CAdjustStat(selectedProfileId, STATS.MARKSMANSHIP, 2)
						CAdjustStat(selectedProfileId, STATS.LEADERSHIP, 5)
						CScreenMsg(string.format("%s изучил новый навык: Офицер", selectedName))
						CResolveEvent(string.format("[%s: получен навык «Офицер», +МЕТ, +ЛИД][+Разведданные] %s возвращается с базы повстанцев и будет готов к заданиям примерно через час.", selectedName, selectedName))
					end
				end
			}
		end
	},
	[2] = -- chain from Event 13
	{
		INIT = function(mercList)
			count = 0
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				x, y, z = CGetCoordinates(id)
				if CGetTownId(x,y) == TOWNS.SANMONA then
					count = count + 1
					selectedName = name
					selectedProfileId = id
				end
			end

			if count == 0 then
				return {
					BodyText = "Вы решили проигнорировать ту загадочную записку.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] Трудно сказать, правильно ли вы поступили, но бережёного бог бережёт.")
					end
				}
			end

			return {
				BodyText = string.format("Между многочисленными барами Сан-Моны какой-то тип привлекает внимание %s и манит на окраину города. Следуя на дистанции, %s понимает, что его уводят всё дальше от людных мест. Становится не по себе.", selectedName, selectedName),
				TopButtonText = "Идти за незнакомцем.",
				BottomButtonText = "Бросить слежку и уйти.",
				Resolution = function(topButton)
					if topButton then
						if count == 1 then
							-- chance to be ambushed if solo
							if math.random(100) < 50 then
								CApplyDamage(selectedProfileId, math.random(15,30))
								CResolveEvent(string.format("Засада! К счастью для %s, один из стрелков оказался слишком нервным и пальнул раньше времени. Приходится со всех ног драпать обратно в город — %s чудом уходит живым.", selectedName, selectedName))
							else
								CAddMoneyToPlayerAccount(10000)
								CScreenMsg("Добыто $10000 из казны Кингпина.")
								CResolveEvent(string.format("[+$10000] «Один пришёл? Смело. Нам удалось... экспроприировать немного денег из заначки Кингпина. Вам они пригодятся больше, чем нам. Удачи». %s забирает деньги и возвращается в Сан-Мону.", selectedName))
							end
						else
							CAddMoneyToPlayerAccount(10000)
							CScreenMsg("Добыто $10000 из казны Кингпина.")
							CResolveEvent("[+$10000] «Нам удалось... экспроприировать немного денег из заначки Кингпина. Вам они пригодятся больше, чем нам. Удачи». Деньги переведены на ваш счёт, а отряд возвращается в Сан-Мону.")
						end
					else
						CResolveEvent("Слишком рискованно. Отряд возвращается под защиту улиц Сан-Моны. Бережёного бог бережёт.")
					end
				end
			}
		end
	},
	[3] = -- chain from Event 26
	{
		INIT = function(mercList)
			mercsInTown = GetMercsInTown(mercList)
			count = 0

			for k,v in pairs(mercList) do
				count = count + 1
			end

			if count == 0 then
				return {
					BodyText = "Похоже, сейчас ваш отряд не может позволить себе поход в бар. Как-нибудь в другой раз.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] Кое-кто из бойцов недовольно ворчит, но война сама себя не выиграет.")
					end
				}
			end

			mercs = GetLargestMercGroup(mercsInTown)
			randomName, randomId = GetRandomMerc(mercs)
			x, y, z = CGetCoordinates(randomId)

			h2h, h2hName, h2hId = CCheckForSkill(SKILLS.HAND_TO_HAND, x, y, z)

			return {
				BodyText = string.format("Группа %s отдыхает в пабе, как вдруг огромный детина влетает прямо в их стол, опрокидывая всю выпивку. Над ним нависает ещё более здоровенный амбал — оба пьяны в стельку и кроют друг друга матом. Первый вскакивает с рёвом и таранит соперника, снося соседние столики. Паб взрывается массовой дракой — никто не прощает пролитую выпивку!", randomName),
				TopButtonText = "Ввязаться в драку!",
				BottomButtonText = "Попытаться всех утихомирить.",
				Resolution = function(topButton)
					if topButton then
						for name, id in pairs(mercsInTown) do
							CAdjustMorale(id, 50)
						end
						
						if h2h == true then
							for name, id in pairs(mercs) do
							CAdjustStat(id, STATS.STRENGTH, 1)
							end
							CResolveEvent(string.format("[Все: +Боевой дух, +СИЛ] Настаёт звёздный час %s, и все следуют его примеру. Летают стулья, трещат столы, целым не остаётся ни один нос. Это побоище можно смело назвать «эпичным». Разгром полный!", h2hName))
						else
							CAddMoneyToPlayerAccount(-15000, true)
							CScreenMsg("Выплачено $15000 за погром в баре.")
							CResolveEvent("[-$15000][Все: +Боевой дух] Нет ничего лучше хорошей пьяной драки для поднятия духа. Команда отлично расслабилась. Жаль только, хозяин бара не оценил и выставил счёт за ремонт.")
						end
					else
						townId, townName = CGetTownId(x, y)

						if h2h == true then
							CAddMoneyToPlayerAccount(-15000, true)
							CScreenMsg("Выплачено $15000 за погром в баре.")
							CAddTownLoyalty(townId, -4000)
							CResolveEvent(string.format("[РУКОПАШНЫЙ БОЙ][-$15000][%s: -Лояльность] Отряд пытается разнять буянов, но у %s свои методы — он сходу вырубает обоих громил. %s впадает в раж, и остаётся только заплатить за разгромленное заведение.", townName, h2hName, h2hName))
						else
							for name, id in pairs(mercsInTown) do
								CAdjustMorale(id, 15)
							end

							CAddTownLoyalty(townId, 4000)
							CResolveEvent(string.format("[%s: +Лояльность][Все: +Боевой дух] Скрутив двух зачинщиков и пообещав налить самым буйным гостям за свой счёт, удаётся погасить конфликт. Хозяин благодарит вас и даже возвращает деньги за выпивку.", townName))
						end

					end
				end
			}
		end
	},
	[4] = -- chain from Event 31
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш доброволец бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			--[[
			START	> pose as recruit	> weapons training		> stat boost OR learn random skill (marksman, auto weapons, heavy weapons, gunslinger)	> END
										> specialist training	> pick one of two random skills (paramedic, technician, demolitions, radio op, scouting, deputy, night ops)	> END
										> basic training		> stat boost OR learn random skill (athletics, stealthy, bodybuilding)	> END
					> target military facilities	> steal documents (+intel)	> END
													> poison garrison (-soldiers)	> END
													> sabotage tanks (-tanks)	> END
													> view enemy positions (global vis), repeatable/automatic?
					> target government facilities	> siphon funds (+$$$)	> END
													> steal documents (+intel)	> END
													> incite uprising (+militia)	> END
													> steal cultural artifacts (+loyalty)	> END
			]]

			poseAsRecruit = {
				Text = "Внедриться под видом новобранца.",
				ResolveText = string.format("%s пройдёт базовый курс подготовки армии Арулько. Как минимум полезно узнать, чему учат врага, а заодно можно и самому чему-нибудь научиться.", selectedName),
				EventId = 5
				}
			targetArmy = {
				Text = "Нацелиться на военные объекты.",
				ResolveText = string.format("В Медуне полно военных баз и складов. %s попробует проникнуть на один из таких объектов.", selectedName),
				EventId = 6
			}
			targetGovernment = {
				Text = "Нацелиться на правительственные здания.",
				ResolveText = string.format("В госучреждениях наверняка хватает ценных сведений. %s проверит их на наличие подходящих целей.", selectedName),
				EventId = 7
			}

			firstOption = {}
			secondOption = {}

			roll = math.random(3)
			if roll == 1 then
				firstOption = poseAsRecruit
				secondOption = targetArmy
			elseif roll == 2 then
				firstOption = poseAsRecruit
				secondOption = targetGovernment
			else
				firstOption = targetArmy
				secondOption = targetGovernment
			end

			return {
				BodyText = string.format("Есть пара многообещающих зацепок, но времени хватит только на одну. На чём сосредоточиться %s?", selectedName),
				TopButtonText = firstOption.Text,
				BottomButtonText = secondOption.Text,
				Resolution = function(topButton)
					if topButton then
						CResolveEvent(firstOption.ResolveText, firstOption.EventId, 72)
					else
						CResolveEvent(secondOption.ResolveText, secondOption.EventId, 72)
					end
				end
			}
		end
	},
	[5] = -- chain from Hidden Event 4
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			basicTraining = {
				Text = "Пройти физподготовку.",
				ResolveText = string.format("%s присоединяется к новобранцам на полосе препятствий. Отличный шанс изучить базовую подготовку солдат, а заодно %s сможет подтянуть собственную форму.", selectedName, selectedName),
				EventId = 8
			}
			specialistTraining = {
				Text = "Записаться на курсы специалистов.",
				ResolveText = string.format("%s решает посмотреть, как армия отбирает и готовит спецов — медиков, радистов и офицеров. Если повезёт, %s сможет перенять пару приёмов.", selectedName, selectedName),
				EventId = 9
			}
			weaponsTraining = {
				Text = "Пройти общую огневую подготовку.",
				ResolveText = string.format("%s решает, что лишняя практика со стволами не помешает. Заодно увидит изнутри, как враг учит своих солдат стрелять.", selectedName),
				EventId = 10
			}

			firstOption = {}
			secondOption = {}

			roll = math.random(3)
			if roll == 1 then
				firstOption = basicTraining
				secondOption = specialistTraining
			elseif roll == 2 then
				firstOption = basicTraining
				secondOption = weaponsTraining
			else
				firstOption = specialistTraining
				secondOption = weaponsTraining
			end


			return {
				BodyText = string.format("Критерии отбора в армию на удивление низкие, и %s без труда зачисляется в часть. Остальные новобранцы — в основном лоялисты под началом иностранных наёмников и кадровых офицеров. Есть пара интересных направлений.", selectedName),
				TopButtonText = firstOption.Text,
				BottomButtonText = secondOption.Text,
				Resolution = function(topButton)
					if topButton then
						CResolveEvent(firstOption.ResolveText, firstOption.EventId, 168)
					else
						CResolveEvent(secondOption.ResolveText, secondOption.EventId, 168)
					end
				end
			}
		end
	},
	[6] = -- chain from Hidden Event 4
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			stealDocuments = {
				Text = "Попытаться выкрасть документы.",
				ResolveText = string.format("%s постарается слить вам максимум секретных бумаг. Конкретной цели нет — пригодится всё, что попадёт под руку.", selectedName),
				EventId = 11
			}
			poisonGarrison = {
				Text = "Попытаться отравить гарнизон.",
				ResolveText = string.format("Гарнизон Медуны мощен, но каждому солдату нужны еда и вода. %s поищет брешь в снабжении, чтобы ослабить оборону города.", selectedName),
				EventId = 12
			}
			sabotageVehicles = {
				Text = "Устроить диверсию на бронетехнике.",
				ResolveText = string.format("Пока вам везло не сталкиваться с основными танковыми силами Королевы, но рано или поздно придётся. Вы приказываете %s вывести их из строя до начала штурма.", selectedName),
				EventId = 13
			}

			firstOption = {}
			secondOption = {}

			roll = math.random(3)
			if roll == 1 then
				firstOption = stealDocuments
				secondOption = poisonGarrison
			elseif roll == 2 then
				firstOption = stealDocuments
				secondOption = sabotageVehicles
			else
				firstOption = poisonGarrison
				secondOption = sabotageVehicles
			end

			return {
				BodyText = string.format("Осмотрев несколько объектов, %s сузил круг до двух уязвимых целей. Заодно он передаёт вам свежие данные о позициях противника.", selectedName),
				TopButtonText = firstOption.Text,
				BottomButtonText = secondOption.Text,
				Resolution = function(topButton)
					CSetEnemyGroupVisibility(true)
					if topButton then
						CResolveEvent(firstOption.ResolveText, firstOption.EventId, 168)
					else
						CResolveEvent(secondOption.ResolveText, secondOption.EventId, 168)
					end
				end
			}
		end
	},
	[7] = -- chain from Hidden Event 4
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			siphonFunds = {
				Text = "Похитить бюджетные средства.",
				ResolveText = string.format("%s поищет способ перенаправить часть государственных доходов из казны Королевы прямиком на ваш счёт.", selectedName),
				EventId = 14
			}
			stealDocuments = {
				Text = "Выкрасть секретные архивы.",
				ResolveText = string.format("Арулько при Королеве насквозь прогнило от коррупции. %s соберёт компромат, который дорого оценят международные игроки.", selectedName),
				EventId = 15
			}
			stealArtifacts = {
				Text = "Вернуть культурные ценности.",
				ResolveText = string.format("Королева собрала во дворце множество бесценных реликвий со всей страны. Если украсть их и вернуть народу, авторитет повстанцев взлетит до небес.", selectedName),
				EventId = 16
			}

			firstOption = {}
			secondOption = {}

			roll = math.random(3)
			if roll == 1 then
				firstOption = siphonFunds
				secondOption = stealDocuments
			elseif roll == 2 then
				firstOption = siphonFunds
				secondOption = stealArtifacts
			else
				firstOption = stealDocuments
				secondOption = stealArtifacts
			end

			return {
				BodyText = string.format("Королеву мало волнует рутинная работа ведомств, пока её власть в безопасности. Поэтому %s будет проще действовать в гражданских зданиях. Есть две зацепки — какую выбрать?", selectedName),
				TopButtonText = firstOption.Text,
				BottomButtonText = secondOption.Text,
				Resolution = function(topButton)
					if topButton then
						CResolveEvent(firstOption.ResolveText, firstOption.EventId, 168)
					else
						CResolveEvent(secondOption.ResolveText, secondOption.EventId, 168)
					end
				end
			}
		end
	},
	[8] = -- chain from Hidden Event 5
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			return {
				BodyText = string.format("Многие новобранцы туговаты на учение, так что %s приходится постоянно прикидываться дилетантом. Скрывать мастерство при таких нагрузках несложно. Неделя адской муштры позади. За это время %s...", selectedName, selectedName),
				TopButtonText = "... сосредоточился на общей физподготовке.",
				BottomButtonText = "... попытался освоить новый навык.",
				Resolution = function(topButton)
					CSetMercCoordinates(selectedProfileId, 5, 3, 0)
					CSendMercOnMiniEvent(selectedProfileId, math.random(24,48))
					CAddIntel(50)
					if topButton then
						CAdjustStat(selectedProfileId, STATS.LIFE, 5)
						CAdjustStat(selectedProfileId, STATS.STRENGTH, 5)
						CAdjustStat(selectedProfileId, STATS.AGILITY, 5)
						CAdjustStat(selectedProfileId, STATS.DEXTERITY, 5)
						CResolveEvent(string.format("[%s: +Здоровье, +СИЛ, +ПДВ, +ЛОВ][+Разведданные] Потратив целую неделю на тренировки, %s не терял времени даром и вышел в лучшей форме за всю жизнь. Скоро %s найдёт момент для побега и доложит о результатах.", selectedName, selectedName, selectedName))
					else
						pool = {
							{
								SkillId = SKILLS.ATHLETICS, 
								SkillName = "Athletics"
							},
							{
								SkillId = SKILLS.BODYBUILDING,
								SkillName = "Bodybuilding"
							},
							{
								SkillId = SKILLS.STEALTHY,
								SkillName = "Stealthy"
							}
						}

						skills = CGetSkills(selectedProfileId)
						finalPool = {}

						for k,v in ipairs(pool) do
							found = false
							for _,id in ipairs(skills) do
								if id == v.SkillId then
									found = true
								end
							end

							if found == false then
								finalPool[#finalPool+1] = v
							end
						end

						-- learn a new skill. or if they already have athletics+bodybuilding+stealthy (!) then just do the same as the first option
						if #finalPool >= 1 then
							index = math.random(#finalPool)
							learned = finalPool[index].SkillName
							CAddSkill(selectedProfileId, finalPool[index].SkillId)
							CResolveEvent(string.format("[%s: получен навык «%s»][+Разведданные] Недели упорных тренировок как раз хватило, чтобы освоить пару новых приёмов, и %s — не исключение. Осталось тихо слинять и выйти на связь.", selectedName, learned, selectedName))
						else
							CAdjustStat(selectedProfileId, STATS.LIFE, 5)
							CAdjustStat(selectedProfileId, STATS.STRENGTH, 5)
							CAdjustStat(selectedProfileId, STATS.AGILITY, 5)
							CAdjustStat(selectedProfileId, STATS.DEXTERITY, 5)
							CResolveEvent(string.format("[%s: +Здоровье, +СИЛ, +ПДВ, +ЛОВ][+Разведданные] Потратив целую неделю на тренировки, %s не терял времени даром и вышел в лучшей форме за всю жизнь. Скоро %s найдёт момент для побега и доложит о результатах.", selectedName, selectedName, selectedName))
						end
					end
				end
			}
		end
	},
	[9] = -- chain from Hidden Event 5
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			pool = {
				{
					SkillId = SKILLS.PARAMEDIC, 
					SkillName = "Paramedic",
					SkillText = "Курс полевого медика."
				},
				{
					SkillId = SKILLS.TECHNICIAN,
					SkillName = "Technician",
					SkillText = "Курс боевого инженера."
				},
				{
					SkillId = SKILLS.DEMOLITIONS,
					SkillName = "Demolitions",
					SkillText = "Курс сапёра-подрывника."
				},
				{
					SkillId = SKILLS.RADIO_OPERATOR,
					SkillName = "Радист",
					SkillText = "Курс связиста."
				},
				{
					SkillId = SKILLS.SCOUTING,
					SkillName = "Scouting",
					SkillText = "Курс разведчика."
				},
				{
					SkillId = SKILLS.DEPUTY,
					SkillName = "Deputy",
					SkillText = "Курс командира."
				},
				{
					SkillId = SKILLS.NIGHT_OPS,
					SkillName = "Ночные операции",
					SkillText = "Курс ночных операций."
				}
			}

			skills = CGetSkills(selectedProfileId)
			finalPool = {}

			for k,v in ipairs(pool) do
				found = false
				for _,id in ipairs(skills) do
					if id == v.SkillId then
						found = true
					end
				end

				if found == false then
					finalPool[#finalPool+1] = v
				end
			end

			firstOption = {}
			secondOption = {}

			if #finalPool >= 2 then
				r1 = math.random(1, #finalPool)
				r2 = math.random(1, #finalPool-1)
				if r1 == r2 then
					r2 = r2 + 1
				end

				firstOption = finalPool[r1]
				secondOption = finalPool[r2]
			elseif #finalPool == 1 then
				firstOption = finalPool[1]
				secondOption = { SkillId = -1, SkillText = "Общая нестроевая подготовка."}
			else
				firstOption = { SkillId = -1, SkillText = "Общая нестроевая подготовка."}
				secondOption = { SkillId = -2, SkillText = "Общая огневая подготовка."}
			end

			return {
				BodyText = string.format("Удивительно, но выбор курсов для специалистов огромен, а снаряжения не жалеют — сразу видно, куда уходит бюджет страны. %s приглянулись два направления.", selectedName),
				TopButtonText = firstOption.SkillText, 
				BottomButtonText = secondOption.SkillText, 
				Resolution = function(topButton)
					CSetMercCoordinates(selectedProfileId, 5, 3, 0)
					CSendMercOnMiniEvent(selectedProfileId, math.random(24,48))
					CAddIntel(50)

					choice = {}
					if topButton then
						choice = firstOption
					else
						choice = secondOption
					end

					if choice.SkillId > 0 then
						CAddSkill(selectedProfileId, choice.SkillId)
						CResolveEvent(string.format("[%s: получен навык «%s»][+Разведданные] То ли %s схватывает на лету, то ли инструкторы знают своё дело, но учёба окупилась сторицей. %s собирает данные о методиках армии, осваивает новый навык и скоро выдвинется в Сан-Мону.", selectedName, choice.SkillName, selectedName, selectedName))
					elseif choice.SkillId == -1 then
						CAdjustStat(selectedProfileId, STATS.LEADERSHIP, 20)
						CAdjustStat(selectedProfileId, STATS.MECHANICAL, 10)
						CAdjustStat(selectedProfileId, STATS.MEDICAL, 10)
						CAdjustStat(selectedProfileId, STATS.EXPLOSIVE, 10)
						CResolveEvent(string.format("[%s: +ЛИД, +МЕХ, +МЕД, +ВЗР][+Разведданные] То ли %s схватывает на лету, то ли инструкторы знают своё дело, но учёба окупилась сторицей. %s изучает методики армии, подтягивает навыки и скоро выдвинется в Сан-Мону.", selectedName, selectedName, selectedName))
					else -- SkillId == -2
						CAdjustStat(selectedProfileId, STATS.AGILITY, 2)
						CAdjustStat(selectedProfileId, STATS.DEXTERITY, 6)
						CAdjustStat(selectedProfileId, STATS.MARKSMANSHIP, 10)
						CResolveEvent(string.format("[%s: +ПДВ, +ЛОВ, +МЕТ][+Разведданные] То ли %s схватывает на лету, то ли инструкторы знают своё дело, но учёба окупилась сторицей. %s изучает методики армии, набивает руку и скоро выдвинется в Сан-Мону.", selectedName, selectedName, selectedName))
					end
				end
			}
		end
	},
	[10] = -- chain from Hidden Event 5
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			return {
				BodyText = string.format("Огневая подготовка поставлена с пугающей эффективностью — заморские инструкторы отрабатывают каждый цент. По любому стволу всегда найдётся эксперт. Усваивают ли это новобранцы — другой вопрос. %s времени не терял и...", selectedName),
				TopButtonText = "... сосредоточился на общей стрельбе.",
				BottomButtonText = "... попытался освоить новый навык.",
				Resolution = function(topButton)
					CSetMercCoordinates(selectedProfileId, 5, 3, 0)
					CSendMercOnMiniEvent(selectedProfileId, math.random(24,48))
					CAddIntel(50)
					if topButton then
						CAdjustStat(selectedProfileId, STATS.AGILITY, 2)
						CAdjustStat(selectedProfileId, STATS.DEXTERITY, 6)
						CAdjustStat(selectedProfileId, STATS.MARKSMANSHIP, 10)
						CResolveEvent(string.format("[%s: +ПДВ, +ЛОВ, +МЕТ][+Разведданные] Неделя интенсивных стрельб не прошла даром — %s теперь бьёт куда точнее прежнего. Скоро %s улучит момент для побега и вернётся к своим.", selectedName, selectedName, selectedName))
					else
						pool = {
							{
								SkillId = SKILLS.MARKSMAN, 
								SkillName = "Marksman"
							},
							{
								SkillId = SKILLS.HEAVY_WEAPONS,
								SkillName = "Тяжёлое оружие"
							},
							{
								SkillId = SKILLS.AUTO_WEAPONS,
								SkillName = "Автоматическое оружие"
							},
							{
								SkillId = SKILLS.GUNSLINGER,
								SkillName = "Gunslinger"
							},
							{
								SkillId = SKILLS.HUNTER,
								SkillName = "Hunter"
							}
						}

						skills = CGetSkills(selectedProfileId)
						finalPool = {}

						for k,v in ipairs(pool) do
							found = false
							for _,id in ipairs(skills) do
								if id == v.SkillId then
									found = true
								end
							end

							if found == false then
								finalPool[#finalPool+1] = v
							end
						end


						-- learn a new skill. or if they already have athletics+bodybuilding+stealthy (!) then just do the same as the first option
						if #pool >= 1 then
							index = math.random(#pool)
							learned = pool[index].SkillName
							CAddSkill(selectedProfileId, pool[index].SkillId)
							CResolveEvent(string.format("[%s: получен навык «%s»][+Разведданные] Недели упорных тренировок хватило, чтобы %s досконально освоил конкретный класс вооружения. Осталось незаметно ускользнуть из лагеря и выйти на связь.", selectedName, learned, selectedName))
						else
							CAdjustStat(selectedProfileId, STATS.AGILITY, 2)
							CAdjustStat(selectedProfileId, STATS.DEXTERITY, 6)
							CAdjustStat(selectedProfileId, STATS.MARKSMANSHIP, 10)
						CResolveEvent(string.format("[%s: +ПДВ, +ЛОВ, +МЕТ][+Разведданные] Неделя интенсивных стрельб не прошла даром — %s теперь бьёт куда точнее прежнего. Скоро %s улучит момент для побега и вернётся к своим.", selectedName, selectedName, selectedName))
						end
					end
				end
			}
		end
	},
	[11] = -- chain from Hidden Event 6
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			return {
				BodyText = string.format("За неделю %s собрал внушительную пачку документов и готов их передать. Пора делать ноги: %s слишком долго мозолил всем глаза, и вокруг сгущаются подозрения. Есть два пути отхода.", selectedName, selectedName),
				TopButtonText = "Уйти пешком под покровом ночи.",
				BottomButtonText = "Угнать транспорт и прорваться.",
				Resolution = function(topButton)
					if topButton then
						CAddIntel(250)
						CSetMercCoordinates(selectedProfileId, 5, 3, 0)
						CSendMercOnMiniEvent(selectedProfileId, math.random(36,72))
						CResolveEvent(string.format("[+Разведданные] Враг не способен перекрыть каждый метр вокруг города, и %s ускользает в темноте. Пеший отход занимает пару дней, но скоро %s вернётся в строй.", selectedName, selectedName))
					else
						CAddIntel(125)
						CSetMercCoordinates(selectedProfileId, 5, 3, 0)
						CSendMercOnMiniEvent(selectedProfileId, math.random(12,24))
						CResolveEvent(string.format("[+Разведданные] Благодаря собранным за неделю пропускам, %s легко проникает в автопарк. Но %s пришлось уходить в спешке, так что часть бумаг осталась за бортом, но вскоре он вернётся к работе.", selectedName, selectedName))
					end
				end
			}
		end
	},
	[12] = -- chain from Hidden Event 6
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			return {
				BodyText = string.format("Подготовив яд, %s находит возможность отравить припасы для частей за пределами Медуны. Перед отходом в Сан-Мону нужно выбрать цель: удар по гарнизону столицы будет мощнее, но ослабить войска по всей стране может быть выгоднее.", selectedName, selectedName),
				TopButtonText = "Отравить гарнизон Медуны.",
				BottomButtonText = "Отравить грузы для провинции.",
				Resolution = function(topButton)
					if topButton then
						CSetMercCoordinates(selectedProfileId, 5, 3, 0)
						CSendMercOnMiniEvent(selectedProfileId, math.random(24,48))
						for i=1,16 do
							for j=1,16 do
								townId, _ = CGetTownId(i,j)
								if townId == TOWNS.MEDUNA then
									CAdjustEnemyStrengthInSector(i, j, -math.random(5,8), -math.random(5,8), -math.random(5,8), 0, 0, 0)
								end
							end
						end
						CResolveEvent(string.format("[МЕДУНА: гарнизон ослаблен] %s выливает яд в продовольственные склады Медуны. Отрава успеет сделать дело до того, как партию спишут. Выполнив задачу, %s уходит в Сан-Мону.", selectedName, selectedName))
					else
						CSetMercCoordinates(selectedProfileId, 5, 3, 0)
						CSendMercOnMiniEvent(selectedProfileId, math.random(24,48))
						for i=1,16 do
							for j=1,16 do
								townId, _ = CGetTownId(i,j)
								if townId == TOWNS.OMERTA
								or townId == TOWNS.DRASSEN
								or townId == TOWNS.ALMA
								or townId == TOWNS.GRUMM
								or townId == TOWNS.CAMBRIA
								or townId == TOWNS.SANMONA
								or townId == TOWNS.ESTONI
								or townId == TOWNS.BALIME
								or townId == TOWNS.CHITZENA then
									CAdjustEnemyStrengthInSector(i, j, -math.random(0,3), -math.random(0,3), -math.random(0,3), 0, 0, 0)
								end
							end
						end
						CResolveEvent(string.format("[ВСЕ ГОРОДА КРОМЕ МЕДУНЫ: гарнизон ослаблен] %s подмешивает яд в обозы, отправляющиеся в разные города страны. Эффект слабее, чем удар в одну точку, но потрёпанные гарнизоны по всей стране — тоже подарок. %s начинает отход в Сан-Мону.", selectedName, selectedName))
					end
				end
			}
		end
	},
	[13] = -- chain from Hidden Event 6
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			return {
				BodyText = string.format("Бронетанковая дивизия Медуны проходит плановое ТО, и %s может этим воспользоваться, чтобы вывести часть машин из строя. Можно пойти дальше и подорвать и технику, и рембазу, но без твёрдых знаний взрывного дела это верная гибель. %s должен...", selectedName, selectedName),
				TopButtonText = "... тихо вывести танки из строя.",
				BottomButtonText = "... устроить масштабный подрыв.",
				Resolution = function(topButton)
					CSetMercCoordinates(selectedProfileId, 5, 3, 0)
					CSendMercOnMiniEvent(selectedProfileId, math.random(24,48))

					if topButton then
						for i=1,16 do
							for j=1,16 do
								townId, _ = CGetTownId(i,j)
								if townId == TOWNS.MEDUNA then
									CAdjustEnemyStrengthInSector(i, j, 0, 0, 0, 0, 0, -1)
								end
							end
						end
						CAdjustStat(selectedProfileId, STATS.MECHANICAL, 5)
						CResolveEvent(string.format("[Успех][%s: +МЕХ] %s проникает в ремонтные боксы армии. Охрана на удивление расхлябанная, и испортить танки на ТО не составляет труда. Не так эффектно, как взрыв, зато надёжно и безопасно. Дело сделано, %s уходит в Сан-Мону.", selectedName, selectedName, selectedName))
					else
						demo, demoName, demoId = CCheckForSkill(SKILLS.DEMOLITIONS, selectedProfileId)
						exp, expName, expId = CGetStat(STATS.EXPLOSIVE, selectedProfileId)

						value = exp
						if demo == true then
							value = value + 25
						end

						admin, troop, elite, robot, jeep, tank = 0, 0, 0, 0, 0, 0
						message = ""

						if value < 50 then
							message = string.format("[Провал] У %s попросту не хватает знаний, чтобы заложить заряд нужной мощности. Времени на запасной план нет, и %s вынужден бежать в Сан-Мону ни с чем.", selectedName, selectedName)
						elseif value < 80 then
							admin, troop, elite = -2, -3, -2
							jeep, tank = -2, -math.random(1,3)
							message = string.format("[Успех][МЕДУНА: бронетехника ослаблена] Скрытые мини-заряды срабатывают на танках обороны Медуны. Полностью уничтожить машины не вышло, но часть техники выведена из строя. %s незаметно скрывается, пока армия ищет виновных.", selectedName)
							CSetEnemyGroupVisibility(true)
						elseif value < 110 then
							admin, troop, elite = -20, -math.random(5,10), -math.random(3,7)
							robot, jeep, tank = -math.random(1,4), -2, -2
							message = string.format("[Успех][МЕДУНА: гарнизон ослаблен] Город сотрясает серия синхронных взрывов — рванули танки на позициях. Большинство превратились в груду металлолома, задев и пехоту рядом. Под шумок %s уходит в Сан-Мону.", selectedName)
							CSetEnemyGroupVisibility(true)
						else
							admin, troop, elite = -20, -math.random(10,15), -math.random(10,15)
							robot, jeep, tank = -math.random(1,4), -10, -10
							message = string.format("[Успех][МЕДУНА: гарнизон сильно ослаблен] Чудовищный взрыв на рембазе сотрясает всю Медуну, вызывая детонацию боекомплекта на готовых к бою машинах. Оборона города понесла тяжелейший урон, а %s растворяется в хаосе.", selectedName)
							CSetEnemyGroupVisibility(true)
						end

						for i=1,16 do
							for j=1,16 do
								townId, _ = CGetTownId(i,j)
								if townId == TOWNS.MEDUNA then
									CAdjustEnemyStrengthInSector(i, j, admin, troop, elite, robot, jeep, tank)
								end
							end
						end
						CResolveEvent(message)
					end
				end
			}
		end
	},
	[14] = -- chain from Hidden Event 7
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			return {
				BodyText = string.format("Неудивительно, что в финансовых потоках страны царит бардак: львиная доля идёт на армию, а на шахты кидают гроши. %s может провернуть быструю цифровую кражу, либо %s задержится на пару дней ради крупного куша.", selectedName, selectedName),
				TopButtonText = "Забрать сколько можно и уходить.",
				BottomButtonText = "Рискнуть и остаться ради куша.",
				Resolution = function(topButton)
					CSetMercCoordinates(selectedProfileId, 5, 3, 0)

					if topButton then
						CSendMercOnMiniEvent(selectedProfileId, math.random(24,48))
						CAddMoneyToPlayerAccount(75000)
						CScreenMsg("Похищено $75000 у Королевы.")
						CResolveEvent(string.format("[+$75000] %s перенаправляет часть резервов на офшорный счёт, откуда деньги отмываются и падают в ваш бюджет. Задание выполнено, %s ищет выход из города в сторону Сан-Моны.", selectedName, selectedName))
					else
						CSendMercOnMiniEvent(selectedProfileId, math.random(120,144))
						CAddMoneyToPlayerAccount(500000)
						CScreenMsg("Похищено $500000 у Королевы.")
						CResolveEvent(string.format("[+$500000] %s переводит на ваш счёт колоссальную сумму. Затем %s потратит пару дней, чтобы замести следы и заткнуть лишние рты, после чего выйдет на связь из Сан-Моны.", selectedName, selectedName))
					end
				end
			}
		end
	},
	[15] = -- chain from Hidden Event 7
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			return {
				BodyText = string.format("Сведения оказались золотой жилой — %s целую неделю собирал компромат и готов к эвакуации. Но часть данных можно пустить в дело прямо сейчас, переманив вражеских солдат на вашу сторону, хотя тогда эти сведения потеряют ценность. Как поступить %s?", selectedName, selectedName),
				TopButtonText = "Эвакуироваться с данными.",
				BottomButtonText = "Попытаться переманить солдат.",
				Resolution = function(topButton)
					CSetMercCoordinates(selectedProfileId, 5, 3, 0)
					CSendMercOnMiniEvent(selectedProfileId, math.random(24,48))

					if topButton then
						CAddIntel(500)
						CResolveEvent(string.format("[+Разведданные] %s завершает план отхода и передаёт собранный массив данных. Информации много, она пригодится. %s уходит в Сан-Мону и будет готов к работе через сутки.", selectedName, selectedName))
					else
						CAddIntel(250)
						leadership, _, __ = CGetStat(STATS.LEADERSHIP, selectedProfileId)
						
						message = ""
						if leadership < 25 then
							message = string.format("[Провал][+Разведданные] У %s не хватает харизмы и лидерских качеств, чтобы кого-то переубедить. Часть данных сгорела, прикрытие раскрыто — %s срочно бежит из Медуны в безопасную Сан-Мону.", selectedName, selectedName)
						elseif leadership < 70 then
							CCreateMilitia(0, 10, 10, 5, 3)
							CAdjustStat(selectedProfileId, STATS.LEADERSHIP, 3)
							message = string.format("[Успех][+Разведданные][%s: +ЛИД] Смешав шантаж, обаяние и смекалку, %s уговаривает солидную группу солдат перейти к повстанцам. Они уже ждут приказов в Сан-Моне, а %s догонит их через день с остатками сведений.", selectedName, selectedName, selectedName)
						else
							CCreateMilitia(0, 0, 25, 5, 3)
							CAdjustStat(selectedProfileId, STATS.LEADERSHIP, 3)
							message = string.format("[Успех][+Разведданные][%s: +ЛИД] Целый взвод элиты Королевы поддаётся уговорам %s и бросает хозяйку ради повстанцев. Бойцы прихватывают лучшее снаряжение и ждут приказов в Сан-Моне. %s подтянется через день с остатком данных.", selectedName, selectedName, selectedName)
						end
						CResolveEvent(message)
					end
				end
			}
		end
	},
	[16] = -- chain from Hidden Event 7
	{
		INIT = function(mercList)
			selectedName = ""
			selectedProfileId = -1
			for name, id in pairs(mercList) do
				time = CGetHoursRemainingOnMiniEvent(id)
				if time > 65000 then
					selectedName = name
					selectedProfileId = id
					break
				end
			end

			if selectedProfileId == -1 then
				-- merc was dismissed/fired/other?
				return {
					BodyText = "Ваш тайный агент бесследно исчез. Где и когда — неизвестно.",
					TopButtonText = "OK",
					BottomButtonText = "OK",
					Resolution = function(topButton)
						CResolveEvent("[Без эффекта] С исчезновением агента окно для внедрения закрывается.")
					end
				}
			end

			return {
				BodyText = string.format("В личной коллекции Королевы полно культурных ценностей Арулько. Народ будет счастлив увидеть хотя бы часть реликвий на прежних местах. С другой стороны, за рубежом коллекционеры готовы отвалить за них кругленькую сумму.", selectedName, selectedName),
				TopButtonText = "Вернуть артефакты местным.",
				BottomButtonText = "Продать частникам — народ не узнает.",
				Resolution = function(topButton)
					CSetMercCoordinates(selectedProfileId, 5, 3, 0)
					CSendMercOnMiniEvent(selectedProfileId, math.random(24,48))

					if topButton then
						CAddTownLoyalty(TOWNS.OMERTA, 10000)
						CAddTownLoyalty(TOWNS.DRASSEN, 10000)
						CAddTownLoyalty(TOWNS.ALMA, 10000)
						CAddTownLoyalty(TOWNS.GRUMM, 10000)
						CAddTownLoyalty(TOWNS.CAMBRIA, 10000)
						CAddTownLoyalty(TOWNS.SANMONA, 10000)
						CAddTownLoyalty(TOWNS.ESTONI, 10000)
						CAddTownLoyalty(TOWNS.BALIME, 10000)
						CAddTownLoyalty(TOWNS.MEDUNA, 10000)
						CAddTownLoyalty(TOWNS.CHITZENA, 10000)
						CAdjustStat(selectedProfileId, STATS.WISDOM, 2)
						CResolveEvent(string.format("[ВСЕ ГОРОДА: +Лояльность][%s: +МДР] %s умудряется незаметно вынести из дворца несколько реликвий. Потребуется около суток на их возвращение владельцам, после чего агент доложит из Сан-Моны.", selectedName, selectedName))
					else
						CAddMoneyToPlayerAccount(100000)
						CScreenMsg("Выручено $100000 за контрабанду артефактов Арулько.")
						CResolveEvent(string.format("[+$100000] %s умудряется незаметно вынести из дворца несколько реликвий. Вывоз за границу займёт около суток, но %s уже нашёл покупателей. Сделав дело, агент отправится из Медуны в Сан-Мону.", selectedName, selectedName))
					end
				end
			}
		end
	}
}
-- end events

--[[
This is the most common entry point into the script. The parameters are:
- mercTable: a table of pairs containing all of the mercs that can be affected by an event. Each pair is formatted { <MercNickname> = <MercProfileId> }.

You should initiate an event by calling ShowMsgBox() with an event indexed in the Events table.
For example:
	ShowMsgBox(Events[1].INIT(mercTable))
]]

function BeginRandomEvent(mercTable)
	-- pick an event at random, or do some logic here before selecting an event

	-- remove all mercs who are on a minievent
	validMercs = {}
	for name,id in pairs(mercTable) do
		if CGetHoursRemainingOnMiniEvent(id) == 0 then
			validMercs[name] = id
		end
	end


	ShowMsgBox(Events[math.random(#Events)].INIT(validMercs))
end

--[[
This is an alternate entry point into the script. The parameters are:
- eventId: an eventId. This should be an event indexed in an event table. Note that 0 is not a valid eventId.
- mercTable: a table of pairs containing all of the mercs that can be affected by an event. Each pair is formatted { <MercNickname> = <MercProfileId> }.

You should initiate an event by calling ShowMsgBox() with an event indexed in the Events or HiddenEvents table.
For example:
	ShowMsgBox(HiddenEvents[1].INIT(mercTable))

You probably won't need to change this.
]]
function BeginSpecificEvent(eventId, mercTable)
	ShowMsgBox(HiddenEvents[eventId].INIT(mercTable))
end
