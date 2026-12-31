#ifndef WORD_NAMES_H
#define WORD_NAMES_H

/* Proper names: first names, surnames (Romanian), regions (counties, states ...) and towns, per
 * language. They have no meaning, only a kind, so they are kept apart from
 * english_words.h: a name equals itself and nothing else.
 *
 * names: separated by |. "~X" = X is a common word too and needs a clear hint
 * (a capital letter, "judetul"); "^X" = likewise,
 * but "din X" is enough for a place. "!X" = X is a word
 * too, but nearly always the name. "A>B" = A is another way to say B.
 * region: the region these towns are in, or NULL.
 * L: 0 en, 1 ro, 2 fr, 3 de, 4 es, 5 hu, 6 sv, 7 tr, 8 nl, 9 pt, 10 ar.
 * More can be added at run time with phrase_name_add(). */
#define NAME_FIRST  0x01u
#define NAME_REGION 0x02u
#define NAME_CITY   0x04u
#define NAME_LAST   0x08u   /* surnames: count only next to a first name */

static const struct { unsigned char L, type; const char *region, *names; } WORD_NAMES[] = {
    {1, NAME_CITY, "Alba",
     "Alba Iulia|Aiud|Blaj|Sebeș|Abrud|Baia de Arieș|Câmpeni|Cugir|"
     "Ocna Mureș|Teiuș|Zlatna"},
    {1, NAME_CITY, "Arad",
     "Arad|Chișineu-Criș|Curtici|Ineu|Lipova|Nădlac|Pâncota|Pecica|Sântana|"
     "Sebiș"},
    {1, NAME_CITY, "Argeș",
     "Pitești|Câmpulung|Curtea de Argeș|Costești|Mioveni|Ștefănești|"
     "Topoloveni"},
    {1, NAME_CITY, "Bacău",
     "Bacău|Moinești|Onești|Buhuși|Comănești|Dărmănești|Slănic-Moldova|"
     "Târgu Ocna|Tg Ocna>Târgu Ocna"},
    {1, NAME_CITY, "Bihor",
     "Oradea|Beiuș|Marghita|Salonta|Aleșd|Nucet|Săcueni|^Ștei|"
     "Valea lui Mihai|Vașcău"},
    {1, NAME_CITY, "Bistrița-Năsăud",
     "Bistrița|Beclean|Năsăud|Sângeorz-Băi"},
    {1, NAME_CITY, "Botoșani",
     "Botoșani|Dorohoi|Bucecea|Darabani|Flămânzi|Săveni"},
    {1, NAME_CITY, "Brașov",
     "Brașov|Codlea|Făgăraș|Săcele|Ghimbav|Predeal|Râșnov|^Rupea|^Victoria|"
     "Zărnești"},
    {1, NAME_CITY, "Brăila",
     "Brăila|Făurei|Ianca|Însurăței"},
    {1, NAME_CITY, "București",
     "București|Bucureștiul>București"},
    {1, NAME_CITY, "Buzău",
     "Buzău|Râmnicu Sărat|Rm Sărat>Râmnicu Sărat|Nehoiu|Pătârlagele|"
     "Pogoanele"},
    {1, NAME_CITY, "Caraș-Severin",
     "Reșița|Caransebeș|Anina|Băile Herculane|Herculane>Băile Herculane|"
     "Bocșa|Moldova Nouă|Oravița|Oțelu Roșu"},
    {1, NAME_CITY, "Călărași",
     "Călărași|Oltenița|Budești|Fundulea|Lehliu Gară|Lehliu>Lehliu Gară"},
    {1, NAME_CITY, "Cluj",
     "Cluj-Napoca|Cluj>Cluj-Napoca|Câmpia Turzii|Dej|Gherla|Turda|Huedin"},
    {1, NAME_CITY, "Constanța",
     "Constanța|Mangalia|Medgidia|Băneasa|Cernavodă|Eforie|Hârșova|Murfatlar|"
     "Năvodari|Negru Vodă|Ovidiu|Techirghiol"},
    {1, NAME_CITY, "Covasna",
     "Sfântu Gheorghe|Târgu Secuiesc|Baraolt|Covasna|Întorsura Buzăului"},
    {1, NAME_CITY, "Dâmbovița",
     "Târgoviște|Moreni|Fieni|Găești|Pucioasa|Răcari|^Titu"},
    {1, NAME_CITY, "Dolj",
     "Craiova|Băilești|Calafat|Bechet|Dăbuleni|Filiași|Segarcea"},
    {1, NAME_CITY, "Galați",
     "Galați|Tecuci|Berești|Târgu Bujor"},
    {1, NAME_CITY, "Giurgiu",
     "Giurgiu|Bolintin-Vale|Mihăilești"},
    {1, NAME_CITY, "Gorj",
     "Târgu Jiu|Tg Jiu>Târgu Jiu|Motru|Bumbești-Jiu|Novaci|Rovinari|"
     "Târgu Cărbunești|Ticleni|Tismana|Turceni"},
    {1, NAME_CITY, "Harghita",
     "Miercurea Ciuc|Gheorgheni|Odorheiu Secuiesc|Toplița|^Bălan|Borsec|"
     "Cristuru Secuiesc|Vlăhița"},
    {1, NAME_CITY, "Hunedoara",
     "Deva|^Brad|Hunedoara|Lupeni|Orăștie|Petroșani|^Vulcan|Aninoasa|^Călan|"
     "Geoagiu|Hațeg|Petrila|Simeria|Uricani"},
    {1, NAME_CITY, "Ialomița",
     "Slobozia|Fetești|Urziceni|^Amara|Căzănești|Fierbinți-Târg|Țăndărei"},
    {1, NAME_CITY, "Iași",
     "Iași|Pașcani|Hârlău|Podu Iloaiei|Târgu Frumos"},
    {1, NAME_CITY, "Ilfov",
     "Bragadiru|Buftea|Chitila|Măgurele|Otopeni|Pantelimon|Popești-Leordeni|"
     "^Voluntari"},
    {1, NAME_CITY, "Maramureș",
     "^Baia Mare|Sighetu Marmației|Sighet>Sighetu Marmației|Baia Sprie|"
     "^Borșa|Cavnic|Dragomirești|Săliștea de Sus|Seini|Șomcuta Mare|"
     "Târgu Lăpuș|Tăuții-Măgherăuș|Ulmeni|Vișeu de Sus"},
    {1, NAME_CITY, "Mehedinți",
     "Drobeta-Turnu Severin|Turnu Severin>Drobeta-Turnu Severin|"
     "Severin>Drobeta-Turnu Severin|Drobeta>Drobeta-Turnu Severin|Orșova|"
     "Baia de Aramă|Strehaia|Vânju Mare"},
    {1, NAME_CITY, "Mureș",
     "Târgu Mureș|Tg Mureș>Târgu Mureș|Reghin|Sighișoara|Târnăveni|Iernut|"
     "Luduș|Miercurea Nirajului|Sângeorgiu de Pădure|Sărmașu|Sovata|Ungheni"},
    {1, NAME_CITY, "Neamț",
     "Piatra-Neamț|^Roman|Bicaz|Roznov|Târgu Neamț"},
    {1, NAME_CITY, "Olt",
     "Slatina|Caracal|Balș|^Corabia|Drăgănești-Olt|Piatra-Olt|^Potcoava|"
     "Scornicești"},
    {1, NAME_CITY, "Prahova",
     "Ploiești|Câmpina|^Azuga|Băicoi|Boldești-Scăeni|Breaza|Bușteni|Comarnic|"
     "Mizil|Plopeni|Sinaia|Slănic|Urlați|Vălenii de Munte"},
    {1, NAME_CITY, "Satu Mare",
     "Satu Mare|Carei|^Ardud|^Livada|Negrești-Oaș|Tășnad"},
    {1, NAME_CITY, "Sălaj",
     "Zalău|Cehu Silvaniei|Jibou|Șimleu Silvaniei"},
    {1, NAME_CITY, "Sibiu",
     "Sibiu|Mediaș|Agnita|Avrig|Cisnădie|Copșa Mică|Dumbrăveni|"
     "Miercurea Sibiului|Ocna Sibiului|^Săliște|Tălmaciu"},
    {1, NAME_CITY, "Suceava",
     "Suceava|Câmpulung Moldovenesc|Fălticeni|Rădăuți|Vatra Dornei|Broșteni|"
     "Cajvana|Dolhasca|^Frasin|Gura Humorului|Liteni|Milișăuți|Salcea|Siret|"
     "Solca|Vicovu de Sus"},
    {1, NAME_CITY, "Teleorman",
     "Alexandria|Roșiorii de Vede|Turnu Măgurele|Videle|Zimnicea"},
    {1, NAME_CITY, "Timiș",
     "Timișoara|Lugoj|Buziaș|Ciacova|^Deta|Făget|Gătaia|Jimbolia|^Recaș|"
     "Sânnicolau Mare"},
    {1, NAME_CITY, "Tulcea",
     "Tulcea|Babadag|Isaccea|Măcin|Sulina"},
    {1, NAME_CITY, "Vaslui",
     "Vaslui|Bârlad|Huși|Murgeni|Negrești"},
    {1, NAME_CITY, "Vâlcea",
     "Râmnicu Vâlcea|Rm Vâlcea>Râmnicu Vâlcea|Drăgășani|Băbeni|Băile Govora|"
     "Băile Olănești|Bălcești|Berbești|Brezoi|Călimănești|Horezu|Ocnele Mari"},
    {1, NAME_CITY, "Vrancea",
     "Focșani|Adjud|Mărășești|Odobești|Panciu"},
    {1, NAME_REGION, NULL,
     "^Alba|Arad|Argeș|Bacău|Bihor|Bistrița-Năsăud|Botoșani|Brașov|Brăila|"
     "București|Buzău|Caraș-Severin|Călărași|Cluj|Constanța|Covasna|"
     "Dâmbovița|Dolj|Galați|Giurgiu|Gorj|Harghita|Hunedoara|Ialomița|Iași|"
     "Ilfov|Maramureș|Mehedinți|Mureș|Neamț|Olt|Prahova|Satu Mare|Sălaj|"
     "Sibiu|Suceava|Teleorman|Timiș|Tulcea|Vaslui|Vâlcea|Vrancea|"
     "Bistrița>Bistrița-Năsăud|Caraș>Caraș-Severin|~Dolci>Dolj|~Doji>Dolj|"
     "~Dolș>Dolj|~Dojii>Dolj|~Arat>Arad|~Uolt>Olt|~Vihor>Bihor|"
     "~Dulcea>Tulcea|~Gorș>Gorj|~Statul Mare>Satu Mare|~Satul Mare>Satu Mare|"
     "~Bistrița Năseud>Bistrița-Năsăud"},
    {1, NAME_FIRST, NULL,
     "Adela|Adelina|Adina|Ada|Adriana|Agata|Alexandra|Alexandrina|Alice|"
     "Alina|Amalia|Amelia|Ana|Anamaria|Anastasia|Anca|Ancuța|Andra|Andrada|"
     "Andreea|Aneta|Angela|Angelica|Anișoara|Antoaneta|Antonela|Antonia|"
     "Arabela|Ariana|Asineta|^Aura|Aurelia|Aurica|^Aurora|Beatrice|Bianca|"
     "Brândușa|Camelia|Carina|Carla|Carmen|Carolina|Casandra|Catinca|"
     "Catrinel|Cecilia|Cezara|Claudia|^Clara|Clementina|Constanța|"
     "Constantina|Corina|Cornelia|Cosmina|^Crina|Cristiana|Cristina|Daciana|"
     "Dana|Daniela|Daria|Delia|Denisa|Despina|Diana|Doina|Domnica|^Dora|"
     "Dorina|Dorotea|Dumitrița|Ecaterina|Elena|Eleonora|Elisabeta|Eliza|"
     "Elvira|Emanuela|Emilia|Erica|Estera|Eugenia|Eva|Evelina|Felicia|"
     "Filofteia|Flavia|^Floarea|Florența|Florentina|Floriana|Florica|Florina|"
     "Gabriela|Geanina|Georgeta|Georgiana|Geta|Gheorghița|Ghizela|Gina|"
     "^Gloria|Grațiela|Greta|Ileana|Ilinca|^Ina|Ioana|Iolanda|Ionela|Irina|"
     "Iris|Isabela|Iulia|Iuliana|Ivona|Izabela|Janina|Jeni|Jenica|Josefina|"
     "Julieta|Karina|Lăcrămioara|Larisa|Laura|Lavinia|Leontina|Lia|Liana|"
     "Lidia|Ligia|Lili|Liliana|Livia|Loredana|Lorena|Lucia|Luciana|Lucreția|"
     "Ludmila|Luiza|Luminița|Magda|Magdalena|Malvina|Manuela|^Mara|Marcela|"
     "Margareta|Maria|Mariana|Maricica|Marieta|Marilena|^Marina|Marinela|"
     "Marioara|Marița|Marta|Matilda|Medeea|Melania|Mia|Mihaela|Milena|"
     "Minodora|Mirabela|Miruna|Mirela|Monica|^Mona|Nadia|^Narcisa|Natalia|"
     "Nela|Nicoleta|Nina|Niculina|Noemi|Oana|Octavia|Olga|Olimpia|Olivia|"
     "Oltea|Ortansa|Otilia|Ozana|Pamela|Patricia|Paula|Paulina|Petronela|"
     "Petruța"},
    {1, NAME_FIRST, NULL,
     "Pompilia|Profira|Rafila|Raluca|Ramona|Rebeca|Renata|Rodica|Romanița|"
     "Roxana|^Roza|Ruxandra|Sabina|Sabrina|Safta|^Sanda|Sanziana|Sara|Saveta|"
     "Silvana|Silvia|Simina|Simona|Smaranda|Sofia|Sonia|Sorana|Sorina|Stana|"
     "Stanca|^Stela|Steliana|Steluța|Suzana|Ștefania|Tamara|Tania|Tatiana|"
     "Teodora|Teodosia|Tereza|Tinca|Tudora|Tudorița|Valentina|Valeria|"
     "Varvara|Vasilica|Venera|Vera|Veronica|Veta|Victorița|Viorela|Viorica|"
     "^Violeta|Virginia|Vlăduța|Voichița|Xenia|Zamfira|Zina|Zoe|Mădălina|"
     "Cătălina|Andrea|Aida|Alesia|Alessia|Alisa|Ariadna|^Anda|Anghelina|"
     "Antonina|Areta|Astrid|Aurelica|Axenia|Bogdana|Briana|Brigitta|Carmina|"
     "Casiana|^Celina|Cerasela|Cleopatra|Crenguța|Damaris|^Dalia|Dănuța|"
     "Debora|Didina|Dochia|Domnița|Dumitra|Edith|Eduarda|Eliana|Elisabeth|"
     "Emma|Ernestina|^Estela|Eufrosina|Evdochia|Fănica|Fevronia|Filoftia|"
     "Francesca|Frusina|Giorgiana|Giulia|Gianina|Ildiko|Ilona|Ingrid|Ioanela|"
     "Ionelia|Ionica|Iosefina|Iasmina|Izabella|^Jana|Jasmina|Judith|Karla|"
     "Katalin|Kinga|Lăcrimioara|^Leana|Lenuța|^Lina|Lorela|Luana|Lucica|Maia|"
     "Marcella|^Marga|Mariea|^Maura|Melisa|Melinda|Mihaiela|^Mimi|Mioara|"
     "Mirona|Nadina|Naomi|Natașa|Neli|Nicola|Nicole|Niculița|Nuța|Ofelia|"
     "Oxana|Paraschiva|Paulica|Persida|Petronia|Rahela|Rebecca|Reka|Roberta|"
     "Romina|Rozalia|Rozina|Rusalina|Ruxanda|Sevasta|Silvica|Sofica|Sorinela|"
     "Stefania|Stelica|Tasia|^Tița|Ticuța|Tudorica|Valerica|Vasilina|"
     "Vicenția|^Voica|Yasmina|Zenovia|Zoica|Achim|Adam|Adelin|Adi|Adrian|"
     "Agripa|Albert|Alex|Alexandru|Alexe|Alin|Anatol"},
    {1, NAME_FIRST, NULL,
     "Andi|Andrei|Anghel|Antim|Anton|Antonie|Antoniu|Apostol|Arcadie|Arsenie|"
     "Augustin|Aurel|Aurelian|Avram|Axinte|Barbu|Bartolomeu|Basarab|Beniamin|"
     "Bogdan|Brăduț|Călin|^Carol|Casian|Cătălin|Cezar|Cicerone|Ciprian|"
     "Claudiu|Codin|Codrin|Codruț|Constantin|Cornel|Corneliu|Corvin|Costache|"
     "Costel|Costică|Costin|Cosmin|Cristi|Cristian|Cristinel|Cristofor|Dan|"
     "Daniel|Darius|David|Decebal|Denis|Dinu|Dionisie|Dorel|Dorian|Dorin|"
     "^Doru|Dragomir|Dragoș|Dumitru|Eduard|Edi|Emanoil|Emanuel|Emil|Emilian|"
     "Eremia|Eric|Eugen|Eusebiu|Fabian|Felix|Filip|Flaviu|Florea|Florentin|"
     "Florian|Florin|Francisc|Gabi|Gabriel|Gavril|Gavrilă|Gelu|George|"
     "Georgian|Gheorghe|Gherasim|Ghiță|Gică|Gicu|Gigel|Gigi|Grigore|"
     "Haralambie|Horațiu|Horea|Horia|Iacob|Iancu|Ianis|Ieremia|Ignat|Ilarion|"
     "Ilie|Inocențiu|Ioachim|Ioan|!Ion|Ionatan|Ionel|Ionică|Ionuț|Iosif|Iov|"
     "Irinel|Iulian|Iuliu|Iustin|Izidor|Jan|Jean|Justin|Laurențiu|Lazăr|"
     "^Leon|Leonard|Leonida|Leontin|Lică|Liviu|Lorin|^Luca|Lucian|Luchian|"
     "Ludovic|Manole|Manolache|Manuel|Marcel|Marcu|Marian|^Marin|Marinel|"
     "Marius|Martin|Matei|Maxim|Mihai|Mihail|Mihăiță|Mihnea|Miluță|Mircea|"
     "Mirel|Miron|Mitică|Mitruț|^Mugur|Mugurel|Nae|Narcis|Nechifor|Nectarie|"
     "Nelu|Neculai|Nichita|Nicodim|Nicolae|Nicolaie|Nicu|Niculae|Nicușor|"
     "Nistor|Norbert|Norocel|Octav|Octavian|Oliver|Ovidiu|Pamfil|Pantelimon|"
     "Patriciu|Paul|Pavel|Petre|Petrică|Petrișor|Petru|Petruț|Pompiliu|Radu|"
     "Rafael|Răducu|Rareș|Răzvan|Relu|Remus|Robert|Robertino|Romeo|Romică|"
     "Romulus|Sabin|Samuel|Sandu|Sava"},
    {1, NAME_FIRST, NULL,
     "Sebastian|Sergiu|^Sever|Severin|Silvestru|Silviu|Simion|Sorin|Sorinel|"
     "Spiridon|Stan|Stelian|Stelică|Ștefan|Ștefăniță|Tănase|Tiberiu|Titi|"
     "Titus|Toader|^Toma|Traian|Tudor|Tudorel|Valentin|Valentino|Valer|"
     "Valeriu|Vali|Vasile|Vasilică|Vicențiu|Victor|Vintilă|Viorel|Virgil|"
     "Visarion|Vlad|Vlăduț|Vladimir|Voicu|Zaharia|Raul|Dănuț|Mădălin|Damian|"
     "Kevin|Timotei|Alessandro|Alessio|Aron|Arpad|Attila|Aurică|Avraam|Ayan|"
     "Bebe|Cătălinel|Costinel|Cosminel|Csaba|Cristică|Darian|Dănilă|Dorinel|"
     "Edmond|Elisei|Emeric|Ernest|Fănel|Fănică|Ferenc|Florică|Florinel|"
     "Francesco|Georgică|^Geo|Ghenadie|Gheorghiță|Giani|Giovani|Gogu|Gyula|"
     "Iani|Ilarie|Ilieș|Istvan|Iulică|Janos|Jozsef|Laszlo|Larion|^Laur|"
     "Leonte|Leonid|Levente|Lorand|Lorenzo|Lucas|Mădălinel|Marinică|Marko|"
     "Maricel|Mario|Matias|Mitrică|Moise|Natan|Neluț|Nicolas|Niculiță|Nuțu|"
     "Onisim|Oscar|Patrick|Paulică|Petronel|Răzvănel|Ricardo|^Rică|Roland|"
     "^Roman|Sami|Samir|Sandor|Sergio|Sevastian|Silvian|Ștefănel|^Teo|Teofil|"
     "Tibor|Titel|Tiberius|Valerică|Vasil|Veaceslav|Vincențiu|Viorică|Vladuț|"
     "Yanis|Yannis|Zoltan|Zsolt"},
    {1, NAME_LAST, NULL,
     "Popescu|Ionescu|Popa|Pop|Radu|Dumitru|Stan|Stoica|Gheorghe|Matei|"
     "Ciobanu|Rusu|Rotaru|Munteanu|Moldovan|Moldoveanu|Ungureanu|Constantin|"
     "Dobre|Barbu|Nistor|Florea|Marin|Dinu|Voicu|Sandu|Cristea|Toma|Olteanu|"
     "Lazăr|Manole|Neagu|Badea|Bălan|Dragomir|Lupu|Mocanu|Oprea|Preda|Tudose|"
     "Tudor|Vlad|Zamfir|Apostol|Bucur|Coman|Diaconu|Enache|Grosu|Iordache|"
     "Mihalache|Năstase|Pavel|Rădulescu|Georgescu|Constantinescu|Marinescu|"
     "Vasilescu|Dumitrescu|Stănescu|Petrescu|Nicolescu|Tănase|Mihăilescu|"
     "Mihai|Iacob|Crăciun|Croitoru|Cojocaru|Morar|Mureșan|Suciu|Ardelean|"
     "Ardeleanu|Lungu|Negru|Albu|Roșca|Roșu|Turcu|Sârbu|Bejan|Chiriac|Pascu|"
     "Ursu|Vasile|Cazacu|Dogaru|Ene|Filip|Grigore|Ispas|Luca|Miron|Nedelcu|"
     "Olaru|Pană|Răileanu|Savu|Tătaru|Velicu|Zaharia|Burlacu|Anghel|Anton|"
     "Avram|Alexandru|Andrei|Antonescu|Aldea|Bogdan|Botezatu|Bratu|Brătianu|"
     "Buzatu|Bunea|Călin|Călinescu|Căpraru|Ceaușescu|Chirilă|Chiriță|Ciocan|"
     "Ciolacu|Ciuperca|Cojocariu|Corbu|Costache|Costea|Costin|Cozma|Cucu|"
     "Damian|Dan|David|Dănilă|Dima|Dincă|Dobrescu|Dobrin|Drăgan|Drăghici|"
     "Drăgulescu|Duca|Dumitrache|Dumitrașcu|Duță|Eftimie|Eminescu|Fieraru|"
     "Filimon|Filipescu|Florescu|Fodor|Frâncu|Frunză|Gavrilă|Ghiță|Gherman|"
     "Gheorghiu|Ghinea|Grecu|Grigorescu|Gușă|Hanganu|Horvath|Hurmuzache|"
     "Iancu|Ignat|Ilie|Iliescu|Ion|Ioniță|Iorga|Iosif|Irimia|Istrate|Ivan|"
     "Ivașcu|Jianu|Kovacs|Lascu|Leonte|Lică|Macovei|Manea|Manolache|"
     "Manolescu|Marcu|Mărginean|Mazilu|Miclea|Mihalcea|Militaru|Mircea|Moise|"
     "Moraru|Muntean|Mușat"},
    {1, NAME_LAST, NULL,
     "Neacșu|Necula|Negoiță|Negrea|Negrescu|Nemeș|Nica|Nicolae|Nicoară|"
     "Niculae|Niculescu|Niță|Nuță|Oancea|Onofrei|Oros|Paraschiv|Parvu|Pârvu|"
     "Pătrașcu|Păun|Petcu|Petre|Pintea|Pintilie|Pîrvu|Pleșa|Ploeșteanu|"
     "Pricop|Prodan|Purcaru|Puiu|Rădoi|Raicu|Roman|Rosetti|Rus|Sabău|Sava|"
     "Scurtu|Sima|Simion|Simionescu|Soare|Sorescu|Stanciu|Stancu|Stavarache|"
     "Stefan|Ștefan|Ștefănescu|Stoian|Stoianovici|Stroe|Szabo|Șerban|Tamaș|"
     "Teodorescu|Timofte|Titulescu|Todea|Trandafir|Trifan|Trif|Tudorache|"
     "Turcanu|Țurcanu|Vaida|Vasiliu|Văduva|Vieru|Vintilă|Visan|Vișan|Vizitiu|"
     "Vlădescu|Vlaicu|Voiculescu|Voinea|Zăvoianu|Zidaru|Nagy|Toth|Molnar|"
     "Varga"},
    {0, NAME_REGION, NULL,
     "Alabama|Alaska|Arizona|Arkansas|California|Colorado|Connecticut|"
     "Delaware|Florida|Georgia|Hawaii|Idaho|Illinois|Indiana|Iowa|Kansas|"
     "Kentucky|Louisiana|~Maine|Maryland|Massachusetts|Michigan|Minnesota|"
     "Mississippi|Missouri|Montana|Nebraska|Nevada|New Hampshire|New Jersey|"
     "New Mexico|New York|North Carolina|North Dakota|Ohio|Oklahoma|Oregon|"
     "Pennsylvania|Rhode Island|South Carolina|South Dakota|Tennessee|Texas|"
     "Utah|Vermont|Virginia|Washington|West Virginia|Wisconsin|Wyoming|"
     "England|Scotland|^Wales|Northern Ireland|Bedfordshire|Berkshire|"
     "Buckinghamshire|Cambridgeshire|Cheshire|Cornwall|Cumbria|Derbyshire|"
     "Devon|Dorset|Durham|Essex|Gloucestershire|Hampshire|Hertfordshire|"
     "~Kent|Lancashire|Leicestershire|Lincolnshire|Norfolk|Northamptonshire|"
     "Northumberland|Nottinghamshire|Oxfordshire|Shropshire|Somerset|"
     "Staffordshire|Suffolk|Surrey|Sussex|Warwickshire|Wiltshire|"
     "Worcestershire|Yorkshire"},
    {0, NAME_CITY, NULL,
     "London|Birmingham|Manchester|Liverpool|Leeds|Sheffield|Bristol|"
     "Newcastle|Nottingham|Leicester|Coventry|Southampton|Portsmouth|"
     "Plymouth|Oxford|Cambridge|~Reading|Brighton|~Bath|York|Norwich|Exeter|"
     "Edinburgh|Glasgow|Aberdeen|Dundee|Cardiff|Swansea|Belfast|Dublin|~Cork|"
     "Galway|Limerick|New York City|New York>New York City|Los Angeles|"
     "Chicago|Houston|~Phoenix|Philadelphia|San Antonio|San Diego|Dallas|"
     "San Jose|^Austin|Jacksonville|Fort Worth|Columbus|^Charlotte|"
     "San Francisco|Indianapolis|Seattle|Denver|Boston|Nashville|Detroit|"
     "Portland|Memphis|Las Vegas|Louisville|Baltimore|Milwaukee|Albuquerque|"
     "Tucson|Sacramento|Atlanta|Kansas City|Miami|Minneapolis|New Orleans|"
     "Cleveland|Tampa|Orlando|Pittsburgh|Cincinnati|Toronto|Montreal|"
     "Vancouver|Ottawa|Calgary|Edmonton|Sydney|Melbourne|Brisbane|Perth|"
     "Adelaide|Auckland|Wellington"},
    {0, NAME_FIRST, NULL,
     "Aaron|Abigail|Adam|Agnes|Alan|Albert|Alex|Alexander|Alfred|Alice|"
     "Alison|Allison|Amanda|^Amber|Amelia|Amy|Andrea|Andrew|Angela|Angus|"
     "Anna|Anne|Annie|Anthony|Archie|Arthur|Ashley|^Austin|Ava|Barbara|Barry|"
     "Beatrice|Ben|Benjamin|Bernard|Beth|Betty|Beverly|~Bill|Billy|~Bob|"
     "Bobby|Bradley|Brandon|Brenda|Brian|Bruce|Bryan|Caitlin|Callum|Cameron|"
     "Carl|^Carol|Caroline|Carolyn|Catherine|Charles|Charlie|^Charlotte|"
     "Chloe|Chris|^Christian|Christina|Christine|Christopher|Claire|Clara|"
     "Colin|Connor|Craig|Curtis|Cynthia|^Daisy|Dan|Daniel|Danielle|Darren|"
     "Dave|David|^Dawn|^Dean|Deborah|Debra|Denise|Dennis|Derek|Diana|Diane|"
     "Donald|Donna|Doris|Dorothy|Douglas|Duncan|Dylan|Edith|Edward|Edwin|"
     "Eileen|Elaine|Eleanor|Elizabeth|Ella|Ellen|Ellie|Emily|Emma|Eric|Ethan|"
     "Eugene|Evelyn|~Faith|Felicity|Fiona|^Florence|Frances|Francis|~Frank|"
     "Fred|Frederick|Gareth|Gary|Gavin|Geoffrey|George|Gerald|Gillian|Gladys|"
     "^Glen|Gloria|Gordon|~Grace|Graham|Greg|Gregory|Hannah|Harold|Harriet|"
     "Harry|Harvey|Hayley|^Heather|Helen|Henry|^Holly|~Hope|Howard|Hugh|Ian|"
     "Irene|^Iris|Isaac|Isabella|Isla|~Jack|^Jackie|Jackson|Jacob|Jacqueline|"
     "Jake|James|Jamie|Jane|Janet|Janice|^Jasmine|Jason|^Jean|Jeff|Jeffrey|"
     "Jennifer|Jenny|Jeremy|Jerry|Jesse|Jessica|Jill|Jim|Jimmy|Joan|Joanna|"
     "Joanne|Joe|Joel|John|Johnny|Jonathan|Jordan|Joseph|Josh|Joshua|Joyce|"
     "Judith|Judy|Julia|Julian|Julie|Justin|Karen|Kate|Katherine|Kathleen|"
     "Kathryn|Katie|Kayla|Keith|Kelly|Ken|Kenneth|Kevin|Kieran|Kim|Kimberly|"
     "Kyle|Larry|Laura|Lauren|Lawrence|Leah|Lee|Leo|Leonard"},
    {0, NAME_FIRST, NULL,
     "Leslie|Lewis|Liam|Lillian|~Lily|Linda|Lindsay|Lisa|Logan|Lois|Louis|"
     "Louise|Lucas|Lucy|Luke|Lynn|Madison|Malcolm|Marcus|Margaret|Maria|"
     "Marie|Marilyn|Marion|~Mark|Martha|Martin|Marvin|Mary|Mason|Matilda|"
     "Matt|Matthew|Maureen|Max|Megan|Melanie|Melissa|Mia|Michael|Michelle|"
     "Mike|Mildred|Mohammed|Molly|Monica|Nancy|Naomi|Natalie|Nathan|Neil|"
     "Nicholas|Nicola|Nicole|Nigel|Noah|Nora|Norma|Norman|^Oliver|Olivia|"
     "Oscar|Owen|Pamela|Patricia|~Patrick|Paul|Paula|Peggy|Peter|Philip|"
     "Phillip|Phoebe|Phyllis|^Poppy|Rachel|Ralph|~Ray|Raymond|Rebecca|"
     "Reginald|Rhys|Richard|~Rob|Robert|~Robin|Roger|Ronald|^Rosemary|~Rose|"
     "Ross|Roy|~Ruby|Russell|Ruth|Ryan|Sally|Sam|Samantha|Samuel|Sandra|Sara|"
     "Sarah|Scott|Sean|Sebastian|Shannon|Sharon|Shaun|Shirley|Simon|Sophia|"
     "Sophie|Spencer|Stacey|Stanley|Stephanie|Stephen|Steve|Steven|Stuart|"
     "~Sue|Susan|Suzanne|Sylvia|Teresa|Terry|Theodore|Theresa|Thomas|Tim|"
     "Timothy|Tina|Toby|Todd|Tom|Tony|Tracy|Trevor|Tyler|Valerie|Vanessa|"
     "Vera|Veronica|Vicky|Victoria|Vincent|^Violet|Virginia|Vivian|Walter|"
     "Wayne|Wendy|~Will|William|Willie|Zachary|Zoe"},
    {2, NAME_REGION, NULL,
     "Auvergne-Rhône-Alpes|^Bourgogne|Bretagne|Corse|Alsace|Lorraine|"
     "Champagne-Ardenne|Picardie|Nord-Pas-de-Calais|Hauts-de-France|"
     "Île-de-France|Normandie|Nouvelle-Aquitaine|Aquitaine|Limousin|"
     "Occitanie|Languedoc-Roussillon|Midi-Pyrénées|Pays de la Loire|Provence|"
     "Provence-Alpes-Côte d'Azur|Franche-Comté|Centre-Val de Loire|Grand Est|"
     "Martinique|Guadeloupe|La Réunion|Mayotte|Guyane|Wallonie|Québec|"
     "Ardèche|Ardennes|Aveyron|Calvados|Charente|Corrèze|Dordogne|Finistère|"
     "Gironde|Hérault|Isère|Jura|Landes|Loiret|Lot-et-Garonne|Morbihan|"
     "Moselle|Oise|Orne|Puy-de-Dôme|Bas-Rhin|Haut-Rhin|Savoie|Haute-Savoie|"
     "Seine-Maritime|Seine-Saint-Denis|Val-de-Marne|Vaucluse|Vendée|Vosges|"
     "Yvelines|Essonne|Hauts-de-Seine"},
    {2, NAME_CITY, NULL,
     "Paris|Marseille|Lyon|Toulouse|~Nice|Nantes|Montpellier|Strasbourg|"
     "Bordeaux|Lille|Rennes|Reims|Saint-Étienne|Toulon|Le Havre|Grenoble|"
     "Dijon|Angers|Nîmes|Villeurbanne|Clermont-Ferrand|Aix-en-Provence|"
     "Le Mans|Brest|~Tours|Amiens|Limoges|Annecy|Perpignan|"
     "Boulogne-Billancourt|Metz|Besançon|Orléans|Rouen|Mulhouse|Caen|Nancy|"
     "Argenteuil|Montreuil|Roubaix|Tourcoing|Avignon|Poitiers|Versailles|"
     "Créteil|~Pau|La Rochelle|Calais|^Cannes|Antibes|Béziers|Colmar|Bourges|"
     "Quimper|^Valence|Troyes|Lorient|Chambéry|Ajaccio|Bastia|Bayonne|"
     "Dunkerque|Bruxelles|Liège|Namur|Charleroi|Genève|Lausanne|Montréal|"
     "Québec"},
    {2, NAME_FIRST, NULL,
     "Adèle|Adrien|Agathe|Agnès|Alain|Albert|Alexandre|Alexis|Alice|Aline|"
     "Amandine|Amélie|Anaïs|André|Andrée|Angélique|Anne|Annie|Antoine|"
     "Antoinette|Arlette|Armand|Arnaud|Arthur|Audrey|Aurélie|Aurélien|"
     "Baptiste|Bastien|Béatrice|Benjamin|Benoît|Bernadette|Bernard|Bertrand|"
     "Brigitte|Bruno|Camille|Carine|Caroline|Catherine|Cécile|Cédric|Céline|"
     "Chantal|Charles|Charlotte|Chloé|Christelle|Christian|Christiane|"
     "Christine|Christophe|^Claire|^Claude|Claudine|Clément|Clémence|Colette|"
     "Corinne|Cyril|Damien|Daniel|Danielle|David|Delphine|Denis|Denise|Diane|"
     "Didier|Dominique|Dorothée|Édith|Édouard|Éliane|Élisabeth|Élise|Élodie|"
     "Émile|Émilie|Emma|Emmanuel|Éric|Estelle|Étienne|Eugène|Évelyne|Fabien|"
     "Fabienne|Fabrice|Fanny|Fernand|Florence|Florent|Florian|^France|"
     "Francine|Francis|Franck|François|Françoise|Frédéric|Gabriel|Gaël|"
     "Geneviève|Geoffrey|Georges|Gérard|Germaine|Ghislaine|Gilbert|Gilles|"
     "Ginette|Gisèle|Grégory|Guillaume|Guy|Hélène|Henri|Hervé|Hubert|Hugo|"
     "Huguette|Inès|Isabelle|Jacqueline|Jacques|Jean|Jean-Claude|"
     "Jean-François|Jean-Louis|Jean-Luc|Jean-Marc|Jean-Michel|Jean-Paul|"
     "Jean-Pierre|Jeanne|Jeannine|Jennifer|Jérémy|Jérôme|Jessica|Joël|Joëlle|"
     "Jonathan|Joseph|Josette|Josiane|Judith|Jules|Julie|Julien|Juliette|"
     "Justine|Karine|Kevin|Laetitia|Laura|Laure|Laurence|Laurent|Léa|Léo|"
     "Léon|Liliane|Lionel|Louis|Louise|Luc|Lucas|Lucie|Lucien|Lucienne|"
     "Ludovic|Lydie|Madeleine|Manon|Marc|Marcel|Marcelle|Margaux|Marguerite|"
     "Marie|Marie-Claude|Marie-Christine"},
    {2, NAME_FIRST, NULL,
     "Marie-Thérèse|^Marine|Marion|Martin|Martine|Mathieu|Mathilde|Maurice|"
     "Maxime|Mélanie|Michel|Michèle|Micheline|Mireille|Monique|Morgane|"
     "Mohamed|Muriel|Myriam|Nadia|Nadine|Nathalie|Nicolas|Nicole|Noémie|"
     "Odette|Odile|Olivier|Océane|Pascal|Pascale|Patrice|Patricia|Patrick|"
     "Paul|Paulette|Pauline|Philippe|^Pierre|Pierrette|Quentin|Rachel|"
     "Raphaël|Raymond|Raymonde|Régine|Régis|Rémi|Renaud|~René|Renée|Richard|"
     "Robert|Roger|Roland|Romain|Sabrina|Samuel|Sandra|Sandrine|Sébastien|"
     "Serge|Simon|Simone|Solange|Sophie|Stéphane|Stéphanie|Sylvain|Sylvie|"
     "Suzanne|Théo|Thérèse|Thierry|Thomas|Valentin|Valérie|Vanessa|Véronique|"
     "Victor|Vincent|Virginie|Viviane|Xavier|Yann|Yannick|Yves|Yvette|Yvonne|"
     "Zoé"},
    {3, NAME_REGION, NULL,
     "Baden-Württemberg|Bayern|Berlin|Brandenburg|Bremen|Hamburg|~Hessen|"
     "Mecklenburg-Vorpommern|Niedersachsen|Nordrhein-Westfalen|"
     "Rheinland-Pfalz|Saarland|Sachsen|Sachsen-Anhalt|Schleswig-Holstein|"
     "Thüringen|Burgenland|Kärnten|Niederösterreich|Oberösterreich|Salzburg|"
     "Steiermark|Tirol|Vorarlberg|Aargau|Graubünden|Wallis|Thurgau|Tessin|"
     "Bern|Zürich|Luzern"},
    {3, NAME_CITY, NULL,
     "Berlin|Hamburg|München|Köln|Frankfurt|Frankfurt am Main>Frankfurt|"
     "Stuttgart|Düsseldorf|Leipzig|Dortmund|~Essen|Bremen|Dresden|Hannover|"
     "Nürnberg|Duisburg|Bochum|Wuppertal|Bielefeld|Bonn|Münster|Karlsruhe|"
     "Mannheim|Augsburg|Wiesbaden|Mönchengladbach|Gelsenkirchen|Braunschweig|"
     "Kiel|Chemnitz|Aachen|~Halle|Magdeburg|Freiburg|Krefeld|Lübeck|Mainz|"
     "Erfurt|Rostock|Kassel|^Hagen|Potsdam|Saarbrücken|Ludwigshafen|"
     "Oldenburg|Osnabrück|Heidelberg|Darmstadt|Regensburg|Ingolstadt|"
     "Würzburg|^Ulm|Heilbronn|Göttingen|Wolfsburg|Bremerhaven|Jena|Trier|"
     "Koblenz|Cottbus|Schwerin|Flensburg|Konstanz|Passau|Bamberg|Bayreuth|"
     "Wien|Graz|Linz|Salzburg|Innsbruck|Klagenfurt|Zürich|Genf|Basel|Bern|"
     "Lausanne|Luzern|Winterthur"},
    {3, NAME_FIRST, NULL,
     "Achim|Adolf|Albert|Alexander|Alexandra|Alfred|Alina|Alois|Amelie|"
     "Andrea|Andreas|Angela|Angelika|Anja|Anke|Anna|Anne|Annemarie|Annette|"
     "Anni|Anton|Antje|Armin|Arno|Arnold|Astrid|August|Axel|Barbara|Bärbel|"
     "Beate|Beatrix|Benedikt|Benjamin|Bernd|Bernhard|Bert|Bettina|Bianca|"
     "Birgit|Björn|Boris|Brigitte|Britta|Bruno|Burkhard|Carina|Carl|Carla|"
     "Carmen|Carolin|Carsten|Charlotte|Christa|Christian|Christiane|"
     "Christina|Christine|Christoph|Clara|Claudia|Clemens|Conny|Cornelia|"
     "Dagmar|Daniel|Daniela|David|Denise|Dennis|Detlef|Diana|Dieter|Dietmar|"
     "Dietrich|Dirk|Doris|Dorothea|Eberhard|Edith|Edgar|Eduard|Elena|"
     "Elfriede|Elisabeth|Elke|Ella|Ellen|Elsa|Emil|Emilia|Emily|Emma|Erich|"
     "Erik|Erika|Erna|^Ernst|Erwin|Esther|Eugen|Eva|Evelyn|Fabian|Felix|"
     "Ferdinand|Finn|Florian|Franz|Franziska|Frauke|Frederik|Frida|"
     "Friederike|Friedhelm|Friedrich|Fritz|Gabi|Gabriele|Georg|Gerald|Gerd|"
     "Gerda|Gerhard|Gertrud|Gisela|Gottfried|Gudrun|Guido|Günter|Günther|"
     "Hanna|Hannah|Hannelore|Hannes|Hans|Hans-Jürgen|Hans-Peter|Harald|"
     "Hartmut|^Heide|Heidi|Heike|Heiko|Heiner|Heinrich|Heinz|Helene|Helga|"
     "Helmut|Hendrik|Henri|Henriette|Herbert|Hermann|Hilde|Hildegard|Holger|"
     "^Horst|Hubert|Hugo|Ida|Ilona|Ilse|Ines|Inge|Ingeborg|Ingo|Ingrid|Irene|"
     "Iris|Irma|Irmgard|Isabel|Isabella|Jakob|Jan|Jana|Janina|Jens|Jessica|"
     "Joachim|Jochen|Johann|Johanna|Johannes|Jonas|Jörg|Josef|Josefine|Julia|"
     "Julian|Juliane|Jürgen|Jutta|Karin|Karl|Karl-Heinz|Karola|Karoline|"
     "Kathrin|Katharina|Katja|Kerstin|Kevin|Kirsten|Klara|Klaus|Konrad|"
     "Konstantin"},
    {3, NAME_FIRST, NULL,
     "Kristin|Kristina|Kurt|Lara|Lars|Laura|Lea|Lena|Leni|Leon|Leonie|"
     "Leonard|Lina|Lisa|Lothar|Louis|Louisa|Luca|Ludwig|Luise|Lukas|Lutz|"
     "Magdalena|Maik|Manfred|Manuela|Marc|Marcel|Marco|Marcus|Margarete|"
     "Margit|Margot|Maria|Marianne|Marie|Marina|Mario|Marion|Markus|Marlene|"
     "Marlies|Martin|Martina|Mathias|Mathilde|Matthias|Max|Maximilian|"
     "Melanie|Mia|Michael|Michaela|Mirko|Monika|Moritz|Nadine|Nadja|Natalie|"
     "Nicole|Nico|Niels|Niklas|Nils|Nina|Norbert|Olaf|Oliver|Oskar|Otto|"
     "Patricia|Patrick|Paul|Paula|Peter|Petra|Philipp|Pia|Rainer|Ralf|Ramona|"
     "Raphael|Rebecca|Regina|Regine|Reiner|Reinhard|Reinhold|Renate|Richard|"
     "Rita|Robert|Robin|Roland|Rolf|^Roman|Romy|Rosa|Rosemarie|Roswitha|Rudi|"
     "Rudolf|Rüdiger|Sabine|Sabrina|Samuel|Sandra|Sara|Sarah|Saskia|"
     "Sebastian|Siegfried|Sigrid|Silke|Silvia|Simon|Simone|Sina|Sofia|Sonja|"
     "Sophia|Sophie|Stefan|Stefanie|Steffen|Stephan|Susanne|Sven|Svenja|"
     "Sybille|Sylvia|Tanja|Theo|Theodor|Theresa|Thomas|Thorsten|Tim|Timo|"
     "Tobias|Tom|Torsten|Udo|Ulrich|Ulrike|Ursula|Ute|Uwe|Valentin|Vanessa|"
     "Vera|Verena|Viktor|Viktoria|Volker|Walter|Waltraud|Werner|Wilfried|"
     "Wilhelm|Wilma|Winfried|^Wolf|Wolfgang|Yvonne"},
    {4, NAME_REGION, NULL,
     "Andalucía|Aragón|Asturias|Baleares|Islas Baleares>Baleares|Canarias|"
     "Islas Canarias>Canarias|Cantabria|Castilla-La Mancha|Castilla y León|"
     "Cataluña|Extremadura|Galicia|Madrid|Murcia|Navarra|País Vasco|"
     "~La Rioja|Comunidad Valenciana|Valencia>Comunidad Valenciana|Álava|"
     "Albacete|Alicante|Almería|Ávila|Badajoz|Barcelona|Burgos|Cáceres|Cádiz|"
     "Castellón|Ciudad Real|Córdoba|^Cuenca|Girona|Granada|Guadalajara|"
     "Guipúzcoa|Huelva|Huesca|Jaén|~León|Lleida|Lugo|Málaga|Ourense|Palencia|"
     "Pontevedra|Salamanca|Segovia|Sevilla|Soria|Tarragona|Teruel|Toledo|"
     "Valladolid|Vizcaya|Zamora|Zaragoza|Jalisco|Nuevo León|^Puebla|Veracruz|"
     "Antioquia|Cundinamarca"},
    {4, NAME_CITY, NULL,
     "Madrid|Barcelona|Valencia|Sevilla|Zaragoza|Málaga|Murcia|Palma|"
     "Palma de Mallorca>Palma|Las Palmas|Bilbao|Alicante|Córdoba|Valladolid|"
     "Vigo|Gijón|Hospitalet|Vitoria|La Coruña|Granada|Elche|Oviedo|Badalona|"
     "Cartagena|Terrassa|Jerez|Sabadell|Móstoles|Santa Cruz de Tenerife|"
     "Pamplona|Almería|Alcalá de Henares|Fuenlabrada|Leganés|San Sebastián|"
     "Getafe|Burgos|Albacete|Santander|Castellón|Alcorcón|Logroño|Badajoz|"
     "Salamanca|Huelva|Marbella|Lleida|Tarragona|~León|Cádiz|Jaén|Ourense|"
     "Girona|Lugo|Cáceres|Toledo|Ciudad de México|Guadalajara|Monterrey|"
     "^Puebla|Tijuana|Bogotá|Medellín|Cali|Barranquilla|Lima|Arequipa|^Quito|"
     "Guayaquil|Caracas|Maracaibo|^Santiago|Valparaíso|Buenos Aires|^Rosario|"
     "Mendoza|Montevideo|La Paz|^Asunción|La Habana|San Juan|Santo Domingo|"
     "Managua|Tegucigalpa|San Salvador"},
    {4, NAME_FIRST, NULL,
     "Adela|Adolfo|Adrián|Adriana|Agustín|Aitor|Alba|Alberto|Alejandra|"
     "Alejandro|Alexia|Alfonso|Alfredo|Alicia|Álvaro|Amalia|^Amparo|Ana|"
     "Andrea|Andrés|^Ángel|Ángela|^Ángeles|Antonia|Antonio|Araceli|Ariadna|"
     "Armando|Arturo|^Asunción|Aurelio|^Aurora|Beatriz|Begoña|Belén|Benito|"
     "Benjamín|Bernardo|^Blanca|Borja|Bruno|Camila|Candela|Carla|Carlos|"
     "Carlota|Carmelo|Carmen|Carolina|Catalina|Cecilia|César|^Clara|Claudia|"
     "^Concepción|^Consuelo|Cristian|Cristina|Cristóbal|Daniel|Daniela|David|"
     "Débora|Diana|Diego|^Dolores|^Domingo|Eduardo|Elena|Elías|Elisa|Eloy|"
     "Elvira|Emilia|Emilio|^Encarnación|Enrique|Ernesto|^Esperanza|Esteban|"
     "Estefanía|Ester|Eugenia|Eugenio|Eva|Fabián|Federico|Felipe|Félix|"
     "Fermín|Fernanda|Fernando|Francisca|Francisco|Gabriel|Gabriela|Gemma|"
     "Gerardo|Germán|^Gloria|Gonzalo|Gregorio|^Guadalupe|Guillermo|Gustavo|"
     "Héctor|Hugo|Ignacio|Iker|Inés|^Inmaculada|Irene|Isabel|Ismael|Iván|"
     "Jaime|Javier|Jesús|Jimena|Joaquín|Joel|Jorge|José|Josefa|Josefina|Juan|"
     "Juana|Julia|Julián|Julio|Laura|^Leandro|Leire|Leonardo|Leonor|Leticia|"
     "Lidia|^Lola|Lorena|Lorenzo|Lourdes|Lucas|Lucía|Luis|Luisa|^Luz|"
     "Macarena|Magdalena|Manuel|Manuela|~Mar|Marcelo|^Marcos|Margarita|María|"
     "Mariana|Mariano|^Marina|Mario|Marisa|Marta|Martín|Martina|Mateo|"
     "Matilde|Mauricio|^Mercedes|Miguel|^Milagros|Miriam|Mónica|Montserrat|"
     "Natalia|Nerea|Nicolás|Noelia|Nora|Norma|Nuria|^Olga|Óscar|Pablo|"
     "^Paloma|Patricia|Patricio|Paula|Paulina|Pedro|^Pilar|Rafael|Ramiro|"
     "Ramón|Raquel|Raúl|Rebeca|Regina|^Remedios"},
    {4, NAME_FIRST, NULL,
     "Ricardo|Roberto|Rocío|Rodrigo|Rogelio|Román|^Rosa|Rosalía|^Rosario|"
     "Rubén|^Salvador|Samuel|Sandra|^Santiago|Sara|Sebastián|Sergio|Silvia|"
     "Simón|Sofía|^Soledad|Sonia|Susana|Tamara|Teresa|^Tomás|Valentina|"
     "Valeria|Vanesa|Verónica|Vicente|Víctor|^Victoria|Violeta|Virginia|"
     "Xavier|Yolanda"},
    {5, NAME_REGION, NULL,
     "Bács-Kiskun|Baranya|Békés|Borsod-Abaúj-Zemplén|"
     "Borsod>Borsod-Abaúj-Zemplén|Csongrád-Csanád|Csongrád>Csongrád-Csanád|"
     "Fejér|Győr-Moson-Sopron|Hajdú-Bihar|~Heves|Jász-Nagykun-Szolnok|"
     "Komárom-Esztergom|Nógrád|~Pest|Somogy|Szabolcs-Szatmár-Bereg|"
     "Szabolcs>Szabolcs-Szatmár-Bereg|Tolna|~Vas|Veszprém|Zala|Budapest"},
    {5, NAME_CITY, NULL,
     "Budapest|Debrecen|Szeged|Miskolc|Pécs|Győr|Nyíregyháza|Kecskemét|"
     "Székesfehérvár|Fehérvár>Székesfehérvár|Szombathely|Szolnok|^Érd|"
     "Tatabánya|Kaposvár|Sopron|Veszprém|Békéscsaba|Zalaegerszeg|~Eger|"
     "Nagykanizsa|Dunakeszi|Hódmezővásárhely|Dunaújváros|Szigetszentmiklós|"
     "~Cegléd|Vác|^Baja|Salgótarján|Ózd|Mosonmagyaróvár|Pápa|Gyula|Gödöllő|"
     "Hajdúböszörmény|Kiskunfélegyháza|Gyöngyös|^Ajka|Orosháza|Kazincbarcika|"
     "Szentes|Jászberény|Esztergom|Siófok|Komárom|Budaörs|Szentendre|^Hatvan|"
     "Keszthely|^Tata|Szekszárd|Paks|Mohács|Balatonfüred|Kolozsvár|"
     "Marosvásárhely|Nagyvárad|Székelyudvarhely|Csíkszereda|Sepsiszentgyörgy|"
     "Temesvár"},
    {5, NAME_FIRST, NULL,
     "Ádám|Adél|Adrienn|Ágnes|Ákos|Aladár|Albert|Alexandra|Alíz|Amália|"
     "Anasztázia|András|Andrea|Anett|Angéla|Anikó|Anita|Anna|Annamária|Antal|"
     "Antónia|Anton|^Áron|Árpád|Attila|Aurél|Balázs|Bálint|Barbara|Barna|"
     "Barnabás|Beáta|Béla|Bence|Benedek|Bernadett|Bertalan|Bettina|Bianka|"
     "Blanka|Boglárka|Boldizsár|Botond|Brigitta|Csaba|Cecília|Csenge|Csilla|"
     "Csongor|Dániel|Dalma|Dávid|Dénes|Diána|Dóra|Dorina|Dominik|Dorottya|"
     "Edina|^Edit|^Elek|Elemér|Eleonóra|Emese|Emil|Emília|Emma|Endre|Enikő|"
     "Erik|Erika|Ernő|Erzsébet|Eszter|Etelka|Éva|Evelin|Fanni|Ferenc|Flóra|"
     "Flórián|Fruzsina|Gábor|Gabriella|Géza|Gergely|Gergő|Gizella|Gréta|"
     "György|Györgyi|Gyöngyi|Gyula|^Hajnalka|Hanna|Hedvig|Henrietta|Henrik|"
     "Hugó|Huba|Ibolya|Ida|Ildikó|Ilona|Imre|Ilka|^Irén|Irma|István|Iván|"
     "Ivett|Izabella|Jakab|János|Janka|Jázmin|Jenő|Johanna|Jolán|József|"
     "Judit|Júlia|Julianna|Kálmán|Kamilla|Károly|Katalin|Kata|Kinga|Kitti|"
     "Klára|Klaudia|Kornél|Kornélia|Kristóf|Krisztián|Krisztina|Laura|László|"
     "Lajos|Lehel|^Léna|Leonóra|Levente|Lídia|Lili|Lilla|Liliána|Lóránt|"
     "^Luca|Lujza|Mátyás|Magdolna|Marcell|Margit|Mária|Mariann|Marianna|"
     "^Márk|Marta|Márta|Martin|Márton|Máté|Melinda|Mihály|Miklós|Milán|^Mira|"
     "Miranda|Mónika|Nándor|Natália|Nikolett|Nikoletta|Nóra|Norbert|Noémi|"
     "Olga|Olivér|Olívia|Orsolya|Oszkár|Ottó|Pál|Patrícia|Patrik|Péter|Petra|"
     "^Piroska|Rebeka|Regina|Réka|Renáta|Richárd|Rita|Róbert|Roland|^Róza|"
     "Rozália|Rudolf|Sándor|Sára"},
    {5, NAME_FIRST, NULL,
     "Sarolta|Sebestyén|Szabina|Szabolcs|Szilárd|Szilveszter|Szilvia|Szonja|"
     "Tamás|Tamara|Teréz|Tibor|Tihamér|Tímea|Tivadar|Tünde|Valéria|Vera|"
     "Veronika|Viktor|Viktória|Vilmos|^Vince|^Virág|Vivien|Zita|Zoé|Zoltán|"
     "Zsanett|Zsófia|Zsolt|Zsombor|Zsuzsa|Zsuzsanna"},
    {6, NAME_REGION, NULL,
     "Blekinge|Dalarna|Gotland|Gävleborg|Halland|Jämtland|Jönköping|Kalmar|"
     "Kronoberg|Norrbotten|Skåne|Stockholm|Södermanland|Uppsala|Värmland|"
     "Västerbotten|Västernorrland|Västmanland|Västra Götaland|Örebro|"
     "Östergötland|Småland|Lappland"},
    {6, NAME_CITY, NULL,
     "Stockholm|Göteborg|Malmö|Uppsala|Västerås|Örebro|Linköping|Helsingborg|"
     "Jönköping|Norrköping|~Lund|Umeå|Gävle|Borås|Södertälje|Eskilstuna|"
     "Halmstad|Växjö|Karlstad|Sundsvall|Östersund|Trollhättan|Luleå|Kalmar|"
     "Kristianstad|Karlskrona|Skövde|Uddevalla|Falun|Varberg|Nyköping|"
     "Skellefteå|Landskrona|Motala|Visby|Kiruna|Borlänge|Lidköping|"
     "Trelleborg|Ystad|Enköping|Sandviken|Härnösand|Helsingfors|Åbo"},
    {6, NAME_FIRST, NULL,
     "Adam|Agneta|Albin|Alexander|Alexandra|Alfred|Alice|^Alma|^Alva|Amanda|"
     "Anders|Andreas|Anette|Anita|Ann|Anna|Annika|Anton|Arne|Arvid|Astrid|"
     "Axel|Barbro|Bengt|Berit|Bertil|Birger|Birgitta|^Björn|^Bo|Britt|^Börje|"
     "Camilla|Carina|Carl|Carolina|Caroline|Cecilia|Charlotte|Christer|"
     "Christian|Christina|Christoffer|Claes|^Dan|Daniel|David|Ebba|Edvin|"
     "Elias|Elin|Elisabet|Elisabeth|Ella|Ellen|Elsa|Elvira|Emelie|Emil|Emma|"
     "Erik|Erika|Ester|Eva|Fanny|Felicia|Filip|Fredrik|Frida|Gabriel|Georg|"
     "Gerd|Gunilla|Gunnar|Gunnel|Gustaf|Gustav|Göran|Gösta|Hanna|Hans|Harald|"
     "Harry|Helena|Henrik|Hugo|Håkan|Ida|Inga|^Inger|Ingemar|Ingrid|Ingvar|"
     "Irene|Isabelle|Isak|Ivar|Jakob|Jan|Jenny|Jens|Jesper|Jessica|Joakim|"
     "Johan|Johanna|John|Jonas|Jonathan|Josef|Josefin|Julia|Jörgen|Kajsa|"
     "Karin|Karl|Katarina|Kenneth|Kent|Kerstin|Kevin|Kjell|^Klara|Kristina|"
     "Kristoffer|Kurt|Lars|Leif|Lena|Leo|Liam|Lilly|Lina|^Linda|Linnea|Lisa|"
     "Lotta|Louise|^Lova|Lovisa|Lucas|Ludvig|Magdalena|Magnus|Maja|Malin|"
     "Marcus|Margareta|Maria|Marianne|Marie|Markus|Martin|Mathias|^Mats|"
     "Matilda|Mattias|Max|Melker|Mikael|^Moa|Mona|Monica|Natalie|Nellie|"
     "Niklas|Nils|Nora|Ola|Olof|Olle|Oliver|Olivia|Oscar|Oskar|Patrik|^Per|"
     "Pernilla|Peter|Petra|Pia|Pontus|Ragnar|Rasmus|Rebecka|Rickard|Robert|"
     "Robin|Roger|Roland|Rolf|Rune|^Saga|Samuel|Sandra|^Sanna|Sara|Sebastian|"
     "Siv|Simon|Sofia|Sofie|Sonja|Stefan|Stellan|^Stig|Stina|Sture|Susanne|"
     "Sven|Svante|Sverker|Therese|Thomas|Tilda|Tobias|Tommy|^Tor|Torbjörn|"
     "Tova|Tove|Tuva|^Ture|Ulf|Ulla|Ulrika|Urban|Valter|Vera"},
    {6, NAME_FIRST, NULL,
     "Viktor|Viktoria|Vilhelm|Viveka|Wilma|William|Yvonne|^Åke|^Åsa|Örjan"},
    {7, NAME_REGION, NULL,
     "^Adana|Adıyaman|Afyonkarahisar|Afyon>Afyonkarahisar|~Ağrı|Aksaray|"
     "Amasya|Ankara|Antalya|Ardahan|Artvin|Aydın|Balıkesir|Bartın|^Batman|"
     "Bayburt|Bilecik|Bingöl|Bitlis|^Bolu|Burdur|^Bursa|^Çanakkale|Çankırı|"
     "^Çorum|Denizli|Diyarbakır|Düzce|Edirne|Elazığ|Erzincan|Erzurum|"
     "Eskişehir|Gaziantep|Antep>Gaziantep|Giresun|Gümüşhane|Hakkari|Hatay|"
     "Iğdır|Isparta|İstanbul|İzmir|Kahramanmaraş|Maraş>Kahramanmaraş|Karabük|"
     "Karaman|~Kars|Kastamonu|Kayseri|Kırıkkale|Kırklareli|Kırşehir|Kilis|"
     "Kocaeli|Konya|Kütahya|Malatya|Manisa|Mardin|Mersin|Muğla|~Muş|Nevşehir|"
     "Niğde|~Ordu|Osmaniye|~Rize|^Sakarya|Samsun|Siirt|Sinop|Sivas|Şanlıurfa|"
     "Urfa>Şanlıurfa|Şırnak|Tekirdağ|^Tokat|Trabzon|Tunceli|Uşak|~Van|Yalova|"
     "Yozgat|Zonguldak"},
    {7, NAME_CITY, NULL,
     "İstanbul|Ankara|İzmir|^Bursa|Antalya|^Adana|Konya|Gaziantep|Şanlıurfa|"
     "Mersin|Diyarbakır|Kayseri|Eskişehir|Samsun|Denizli|Malatya|Trabzon|"
     "Erzurum|^Sakarya|Adapazarı|İzmit|Gebze|Tarsus|İskenderun|Antakya|"
     "Bodrum|Marmaris|Fethiye|Alanya|Kuşadası|Çorlu|Edirne|Kadıköy|Üsküdar|"
     "Beşiktaş|Beyoğlu|Bakırköy|Çankaya|Karşıyaka|Bornova|Balıkesir|Manisa|"
     "Sivas|Elazığ|Tekirdağ|Bandırma|Nazilli|Lefkoşa"},
    {7, NAME_FIRST, NULL,
     "Abdullah|Adem|Adnan|Ahmet|Ali|Alper|^Arda|Arif|Arzu|Asiye|^Aslı|Asuman|"
     "Atilla|Aydın|~Ayhan|Ayla|Aylin|Aynur|Aysel|Aysun|Ayşe|Ayşegül|Aytaç|"
     "Aziz|^Bahar|Bahadır|Banu|^Barış|Başak|Batuhan|^Bayram|Behçet|Beren|"
     "Berk|Berkay|Berna|Betül|Beyza|Bilal|Bilge|Buket|Burak|Burcu|Burhan|"
     "^Buse|Bülent|Büşra|^Can|^Canan|Cem|Cemal|Cemil|Cengiz|Ceren|Cihan|"
     "^Coşkun|^Damla|^Defne|^Demet|~Deniz|^Derya|Didem|^Dilek|^Doğan|^Duygu|"
     "Ebru|^Ece|Ecem|Eda|^Ege|Ekrem|^Ela|Elif|Emel|^Emin|^Emine|^Emir|Emrah|"
     "Emre|Enes|^Engin|Ercan|Erdal|Erdem|^Eren|Ergün|Erhan|Erkan|Erol|Ersin|"
     "Ertuğrul|^Esin|Esma|^Esra|Eyüp|Ezgi|Fadime|Faruk|^Fatih|Fatma|Ferhat|"
     "Feride|Fevzi|Figen|Fikret|^Filiz|^Funda|Furkan|Füsun|Gamze|^Gizem|"
     "^Gonca|Gökçe|Gökhan|Göksel|Gül|Gülay|Gülcan|Gülsüm|Gülşen|Güner|^Güven|"
     "Hacer|Hakan|^Hale|Halil|^Halime|Hamza|Handan|^Hande|Hanife|Harun|Hasan|"
     "Hatice|Havva|Hayriye|Hilal|Hüseyin|Hülya|İbrahim|İclal|İdris|İlhan|"
     "İlker|İlknur|İpek|İrem|İrfan|İsmail|İsmet|Kaan|Kadir|Kamil|Kemal|Kenan|"
     "Kerem|^Kerim|Koray|Kübra|Kürşat|^Lale|Leyla|Levent|Mahmut|Mehmet|"
     "^Melek|^Melike|Melis|Meltem|Meral|Merve|Mert|Meryem|Mesut|Metin|Mine|"
     "Miraç|Muhammed|Murat|Musa|Mustafa|^Mutlu|Müge|Nalan|^Nazlı|Nazım|"
     "Necati|Necla|Nermin|Nesrin|Neslihan|Nevin|Nihal|Nihat|Nilay|Nilgün|"
     "Nilüfer|Nuran|Nuray|Nurcan|Nuri|Nurten|Oğuz|Oğuzhan|Okan|Oktay|Onur|"
     "Orhan|Osman|Oya|Ozan|Ömer|Özcan|Özden|Özge|^Özgür|Özkan|Özlem|Pelin|"
     "Pınar|Rabia|Ramazan|Recep|Refik|Remzi|Rıdvan|Rıza|Rukiye|Sadık"},
    {7, NAME_FIRST, NULL,
     "Salih|Sami|Sebahat|^Seda|Sedat|Sefa|Selçuk|^Selim|^Selin|Selma|Semih|"
     "Semra|Serap|Serdar|Serhat|Serkan|Serpil|Sevda|^Sevgi|Sevil|Sevim|"
     "^Sevinç|Seyfi|Sezen|Sibel|Sinan|Soner|Suat|^Sultan|Süleyman|Sümeyye|"
     "Şebnem|Şenay|Şenol|Şerife|Şevket|Şeyma|Şükrü|Tahsin|Tamer|Taner|Tarık|"
     "Tayfun|Tolga|^Tuba|Tuğba|Tuğçe|Tuncay|Turgut|Türkan|^Ufuk|^Uğur|^Umut|"
     "^Ümit|Ünal|Vedat|Veli|Volkan|^Yağmur|Yakup|Yalçın|Yaren|Yasemin|^Yaşar|"
     "Yasin|Yavuz|Yeliz|Yeşim|^Yıldız|Yılmaz|^Yiğit|Yunus|Yusuf|Yüksel|"
     "^Zafer|Zehra|Zekeriya|Zeki|Zeliha|Zerrin|Zeynep|Zuhal|Zübeyde"},
    {8, NAME_REGION, NULL,
     "Drenthe|Flevoland|Friesland|Gelderland|Groningen|Limburg|Noord-Brabant|"
     "Brabant>Noord-Brabant|Noord-Holland|Overijssel|Utrecht|Zeeland|"
     "Zuid-Holland|Antwerpen|Henegouwen|Luik|Oost-Vlaanderen|West-Vlaanderen|"
     "Vlaams-Brabant|Vlaanderen|Wallonië"},
    {8, NAME_CITY, NULL,
     "Amsterdam|Rotterdam|Den Haag|Utrecht|Eindhoven|Groningen|Tilburg|"
     "Almere|Breda|Nijmegen|Apeldoorn|Haarlem|Arnhem|Enschede|Amersfoort|"
     "Zaandam|Den Bosch|Zwolle|Leiden|Zoetermeer|Leeuwarden|Maastricht|"
     "Dordrecht|Alphen aan den Rijn|Alkmaar|Emmen|Delft|Venlo|Deventer|"
     "Helmond|Hilversum|Amstelveen|Heerlen|Hoofddorp|Purmerend|Schiedam|"
     "Lelystad|Gouda|^Hoorn|Vlaardingen|^Roosendaal|^Assen|Bergen op Zoom|"
     "Roermond|Middelburg|Vlissingen|Antwerpen|Gent|Brugge|Leuven|Brussel|"
     "Mechelen|Aalst|Kortrijk|Hasselt|Oostende|Genk|Luik|^Namen"},
    {8, NAME_FIRST, NULL,
     "Adriaan|Albert|Alexander|Alex|Amber|Andrea|André|Anita|Anja|Anke|Anna|"
     "^Anne|Annelies|Annemarie|Annie|Anouk|Anton|Antoon|Arie|Arjan|Arnold|"
     "Astrid|Barbara|^Bart|^Bas|Beatrix|Bea|Ben|Bernard|Bert|Bianca|Bob|"
     "Boris|Bram|Brigitte|Britt|Carla|Carlo|Carolien|Caroline|Catharina|Cees|"
     "Charlotte|Chantal|Christiaan|Christina|Cindy|Claudia|Coen|Cor|Corrie|"
     "Cornelis|Daan|Daniël|Danielle|David|Dennis|Diana|Dick|Diederik|Dirk|"
     "Dolf|Dorien|Eefje|Elise|Elisabeth|Ellen|^Els|Elsa|Emma|Eric|Erik|Erwin|"
     "Esmée|Esther|Eva|Evelien|Femke|Fleur|^Floor|Floris|Fred|Frank|Frans|"
     "Freek|Frits|Geert|Geertje|Gerard|Gerda|Gerrit|Gert|Gijs|Greet|Guido|"
     "Guus|Hanna|Hanneke|Hans|Harm|Harrie|Heleen|Helena|Hendrik|Henk|"
     "Henriëtte|Herman|Hilde|Hugo|Ilse|^Ine|Inge|Ingrid|Irene|Iris|Isabel|"
     "Ivo|Jaap|Jack|Jacob|Jacqueline|Jan|Janneke|Jannie|Jantje|Jasper|Jelle|"
     "Jeroen|Jesse|Jessica|Joep|Johan|Johanna|Johannes|Joke|Jolanda|Joost|"
     "Joris|Josephine|Judith|Julia|Jurgen|Karel|Karin|Kees|Kevin|Kim|Klaas|"
     "Koen|Kris|Lars|Laura|Lena|Leo|^Lies|Lieke|Lien|^Lieve|Linda|Lisa|"
     "Lisette|Liesbeth|Lotte|Louis|Louise|Luc|Lucas|Luuk|Maaike|Maarten|"
     "Machteld|Manon|Marc|Marcel|Margriet|Maria|Marian|Marianne|Marie|"
     "Marieke|Marijke|Marije|Marina|Mark|Marleen|Marloes|Martijn|Martine|"
     "Mathijs|Max|Menno|Mia|Michael|Michiel|Mieke|Mila|Milan|Mirjam|Monique|"
     "Nadine|Nico|Nicole|Niels|Nienke|Nina|Noah|Noor|Olaf|Oscar|Patricia|"
     "Patrick|Paul|Paula|Peter|Petra|Pieter|Piet|^Pim|^Rens|Renske|René|"
     "Richard|^Rick|Rik|Ria|Rianne|^Rob|Robbert|Robin|Roel|Roland|Ronald|"
     "^Roos"},
    {8, NAME_FIRST, NULL,
     "Rosa|Rudolf|Ruben|Ruud|Ruth|Saar|Sabine|^Sam|Sander|Sandra|Sanne|Sara|"
     "Saskia|Sebastiaan|Sem|Simon|Simone|Sjoerd|Sofie|Sophie|Stefan|Stefanie|"
     "Steven|Stijn|Suzanne|Sven|Sylvia|Tess|Theo|Thea|Thijs|Thomas|Tim|Timo|"
     "Tineke|Tom|Ton|Truus|Twan|Vera|Veerle|Victor|Vincent|Walter|Wendy|"
     "Wesley|Willem|Willemijn|Wilma|Wim|Wouter|Yvonne|Yvette|Zoë"},
    {9, NAME_REGION, NULL,
     "Aveiro|~Beja|Braga|Bragança|Castelo Branco|Coimbra|Évora|~Faro|~Guarda|"
     "Leiria|Lisboa|Portalegre|~Porto|^Santarém|Setúbal|Viana do Castelo|"
     "Vila Real|^Viseu|Açores|Madeira|Algarve|Alentejo|Minho|~Acre|Alagoas|"
     "Amapá|Amazonas|^Bahia|Ceará|Espírito Santo|Goiás|Maranhão|Mato Grosso|"
     "Mato Grosso do Sul|Minas Gerais|^Pará|Paraíba|Paraná|Pernambuco|Piauí|"
     "Rio de Janeiro|Rio Grande do Norte|Rio Grande do Sul|Rondônia|Roraima|"
     "Santa Catarina|São Paulo|Sergipe|Tocantins|Distrito Federal"},
    {9, NAME_CITY, NULL,
     "Lisboa|~Porto|Braga|Coimbra|Aveiro|~Faro|Setúbal|Évora|Funchal|"
     "Ponta Delgada|Vila Nova de Gaia|Gaia>Vila Nova de Gaia|Matosinhos|"
     "^Amadora|Almada|Sintra|Cascais|Oeiras|Guimarães|^Viseu|Leiria|"
     "^Santarém|~Beja|Barcelos|Portimão|^Lagos|Tavira|São Paulo|"
     "Rio de Janeiro|Brasília|^Salvador|^Fortaleza|Belo Horizonte|Manaus|"
     "Curitiba|^Recife|Porto Alegre|^Belém|Goiânia|Guarulhos|Campinas|"
     "São Luís|São Gonçalo|Maceió|Duque de Caxias|^Natal|Teresina|"
     "Campo Grande|João Pessoa|Osasco|Santo André|Ribeirão Preto|Uberlândia|"
     "Sorocaba|Cuiabá|Joinville|Florianópolis|Londrina|Niterói|^Vitória|"
     "Aracaju|^Santos|Luanda|Maputo"},
    {9, NAME_FIRST, NULL,
     "^Abel|Adelaide|Adriana|Adriano|Afonso|Alberto|Alda|Alexandra|Alexandre|"
     "Alfredo|Alice|Aline|Álvaro|Amanda|Amélia|^América|Ana|Anabela|André|"
     "Andreia|Ângela|Aníbal|Antónia|António|Antônio|Armando|Arnaldo|Artur|"
     "Augusto|^Aurora|Bárbara|Beatriz|Benedito|Bernardo|Bianca|^Branca|Bruna|"
     "Bruno|Camila|Carina|Carla|Carlos|Carlota|Carmen|Carolina|Catarina|"
     "Cecília|Célia|César|^Clara|Cláudia|Cláudio|^Conceição|Cristiana|"
     "Cristiano|Cristina|Cristóvão|Daniel|Daniela|David|Débora|Denise|Diana|"
     "Diogo|Dinis|^Domingos|Duarte|Edgar|Edson|Eduarda|Eduardo|Elena|Elisa|"
     "Elisabete|Elsa|Emília|Emanuel|Ernesto|Ester|Eugénia|Eva|Fábio|Fabiana|"
     "Fátima|Felipe|Filipa|Filipe|Fernanda|Fernando|Flávia|Flávio|Francisca|"
     "Francisco|Gabriel|Gabriela|Geraldo|Gilberto|Gisela|Gonçalo|^Graça|"
     "Guilherme|Gustavo|Helena|Hélder|Henrique|Hugo|Inês|Irene|Isabel|"
     "Isabela|Isaura|Ivo|Ivone|Jaime|João|Joana|Joaquim|Joel|Jorge|José|"
     "Josefa|Júlia|Juliana|Júlio|^Lara|Larissa|Laura|Leandro|Leonardo|Leonor|"
     "Letícia|Lídia|Liliana|Lorena|Lourenço|Lúcia|Luciana|Luciano|Lucas|Luís|"
     "Luísa|Luiz|Luiza|Madalena|Mafalda|Manuel|Manuela|Marcelo|Márcia|Márcio|"
     "^Marco|^Marcos|Margarida|Maria|Mariana|Mário|Marisa|Marta|Martim|"
     "Matheus|Mateus|Matilde|Maurício|Mauro|Micaela|Miguel|Mónica|Mônica|"
     "Nádia|Natália|Nélson|Nelson|Nicolau|Noémia|Nuno|Octávio|Odete|^Olga|"
     "Olívia|Orlando|Óscar|Osvaldo|Patrícia|Paula|Paulo|Pedro|Priscila|"
     "Rafael|Rafaela|Raimundo|Raquel|Raul|Regina|Renata|Renato|Ricardo|^Rita|"
     "Roberta|Roberto"},
    {9, NAME_FIRST, NULL,
     "Rodrigo|Rogério|Romeu|Ronaldo|^Rosa|Rosana|Rosária|Ruben|Rui|Rute|"
     "Sabrina|^Salvador|Samuel|Sandra|Santiago|Sara|Sebastião|Sérgio|Sílvia|"
     "Sílvio|Simão|Simone|Sofia|Sónia|Sônia|Susana|Tânia|Tatiana|Telma|"
     "Teresa|Tiago|Tomás|^Tomé|Valentim|Valéria|Vanessa|Vasco|^Vera|Verónica|"
     "Vicente|Victor|Vítor|Virgínia|^Vitória|Viviane|Wagner|Xavier|Zulmira"},
    {10, NAME_REGION, NULL,
     "القاهرة|الجيزة|الإسكندرية|الدقهلية|الشرقية|القليوبية|المنوفية|الغربية|"
     "البحيرة|كفر الشيخ|دمياط|بورسعيد|الإسماعيلية|السويس|الفيوم|بني سويف|"
     "المنيا|أسيوط|سوهاج|قنا|الأقصر|أسوان|مطروح|الرياض|مكة المكرمة|"
     "مكة>مكة المكرمة|المدينة المنورة|القصيم|عسير|تبوك|حائل|جازان|نجران|"
     "الباحة|الجوف|أبوظبي|دبي|الشارقة|عجمان|الفجيرة|رأس الخيمة|بغداد|البصرة|"
     "نينوى|أربيل|النجف|كربلاء|دمشق|حلب|حمص|حماة|اللاذقية|درعا|إدلب|عمّان|"
     "إربد|الزرقاء|بيروت"},
    {10, NAME_CITY, NULL,
     "القاهرة|الإسكندرية|الجيزة|بورسعيد|السويس|المنصورة|طنطا|أسيوط|الأقصر|"
     "أسوان|الزقازيق|دمنهور|الرياض|جدة|مكة المكرمة|مكة>مكة المكرمة|"
     "المدينة المنورة|الدمام|الخبر|الطائف|تبوك|بريدة|أبها|دبي|أبوظبي|الشارقة|"
     "العين|عجمان|الدوحة|المنامة|مسقط|صلالة|صنعاء|عدن|تعز|بغداد|البصرة|"
     "الموصل|أربيل|كركوك|النجف|كربلاء|دمشق|حلب|حمص|حماة|اللاذقية|بيروت|"
     "طرابلس|صيدا|عمان|إربد|الزرقاء|العقبة|القدس|غزة|رام الله|نابلس|الخليل|"
     "الخرطوم|أم درمان|بنغازي|مصراتة|تونس|صفاقس|سوسة|الجزائر|وهران|قسنطينة|"
     "عنابة|الدار البيضاء|الرباط|فاس|مراكش|طنجة|أكادير|مكناس|نواكشوط"},
    {10, NAME_FIRST, NULL,
     "أحمد|محمد|محمود|مصطفى|علي|حسن|حسين|عمر|عثمان|خالد|يوسف|إبراهيم|إسماعيل|"
     "عبدالله|عبدالرحمن|عبدالعزيز|سعيد|سعد|سلمان|سليمان|فهد|فيصل|فارس|طارق|"
     "ياسر|ياسين|زياد|زيد|هاني|هشام|وليد|وائل|كريم|كمال|جمال|جميل|أشرف|أيمن|"
     "أسامة|أنس|إياد|باسم|بلال|تامر|حازم|حاتم|حمزة|رامي|رائد|راشد|رشيد|رضا|"
     "رياض|سامي|سامر|سمير|شريف|صالح|صلاح|ضياء|عادل|عامر|عبدو|عصام|عماد|عمرو|"
     "غسان|فادي|فؤاد|فراس|قاسم|لؤي|ماجد|مازن|ماهر|مجدي|مروان|معاذ|منصور|منير|"
     "مهند|موسى|نادر|ناصر|نبيل|نزار|هادي|هيثم|يحيى|يعقوب|بدر|بشار|ثامر|جابر|"
     "جاسم|فاطمة|عائشة|خديجة|مريم|زينب|سارة|ليلى|نور|هدى|منى|سلمى|سعاد|سميرة|"
     "سناء|شيماء|صفاء|ريم|رنا|رانيا|رغد|رشا|دعاء|دينا|داليا|حنان|هبة|هند|"
     "هالة|نادية|نجلاء|نهى|نورة|نوال|لمياء|لينا|لطيفة|كوثر|ماجدة|مها|ميساء|"
     "نسرين|ياسمين|آمنة|آية|أسماء|أمل|أميرة|أمينة|إيمان|إسراء|ابتسام|بثينة|"
     "بسمة|تغريد|جميلة|جنى|حليمة|رقية|زهراء|سحر|سهام|سهير|شهد|عبير"},
    {10, NAME_FIRST, NULL,
     "عفاف|علياء|غادة|فرح|فريدة|كريمة|لبنى|مروة|ملك|منال|ندى|وفاء|يسرا"}
};

#endif
