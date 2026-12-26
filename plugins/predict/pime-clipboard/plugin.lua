-- pime-clipboard: clipboard history, smart search, classification and retention.
--
-- The host owns platform clipboard access, byte assets and offline OCR: it
-- reads enabled formats, writes assets under its data directory, and forwards
-- flat percent-encoded records on UPDATE / COMMAND. The plugin owns ordered
-- history, taxonomy, secret masking, multi-token + pinyin-initial search,
-- notes/edits, tab counts and retention.

local settings = {
  enabled = true,
  max_items = 200,
  retention_days = 30,
  preview_chars = 80,
  inline_chars = 2048,
  capture_text = true,
  capture_images = true,
  ocr_images = true,
  capture_files = true,
  max_image_mb = 32,
  secret_mode = "mask",
  source_app = true,
  move_to_top = true,
  click_behavior = "paste_single",
  density = "standard",
  tabs_images = true,
  tabs_links = true,
  tabs_files = true,
  tabs_pinned = true,
  hotkey = "ctrl_alt_v",
  paused = false,
  fetch_url_titles = false,
  double_copy = "none",
  excluded_apps = "",
}

local KEY = "history"
local MAX_EMIT = 200
local cached_raw = nil
local cached_history = nil
local IDLE_REPLY = { state = {}, workspace = {}, handled = false, commands = {} }

-- ---- CJK pinyin initials table (U+4E00..U+9FA5) ---------------------------

local HANZI_INIT = table.concat({
  "ydkqsxhwzssxjbymgcczqpssqbycdscdqldylybsgjgypzjjfgcclzzbwdwzdljpfjanwjjtmyyzwzhflyppqhgccyhymjqy",
  "xxgjx.sdsjnjjsmhml.rxyfsnqsyzzqlgqllyjlgyzssecykyyhqwjssggyxyqyjtwkdjhychmyxjtlxjyqbyxdldmrrjjwy",
  "srldzjpcbzjjbrcfslbczstzfxxthtrqggbdlyccscymmrfcyqzpwwjjffcrwfdfzqpyddwyxkyjawjffxjpdftzyhhycysw",
  "ccyqsclcxxwzcxnbgnnxbxlzsqcbsgpysczdhmdzbqbzcwdzzyytzhbtsyyfzgntnxqywqykbphglxgybfmjebjhhgqtjcys",
  "xstkzglyckglysmzxyalmeldccxgzyrcxsdltjzcqkcnnjwhjczzcqljststbnxbtyjceqxgkwjyflzqlyhjqspsfxlfpbys",
  "xxxydcczylllsjxfhjxpjbcffyabyxbcczbjyclwlczggbtssmdtjcxpthyqtgjjhcjfzkjzjqnlzwlslhdzbwjncjzyzsqn",
  "ycqynzcjjwybrtwpyftwexcskdzctbxhyzcayjxzcfbzzmjyxxcdczottbzljwfcksssxfyrlnyjmbdthjxsqjccsbxrytsy",
  "fbjdztgbcnclcyzzpsacyzcscjcshzqydxlbpjllmqxtydzxsqjtzpxlcglqccwjbhctdjjsfxjejjzlbgxsxjmyjjqpfzas",
  "yjncydjxkjcdjszcbartcclnjqmwnqnclllkbdbzzsyhqcltwlccxshllzntylnewyzyxczxxgdkdmtcedeqtsyys.d.d..s",
  "d.j.hrwnqlsbglxhlgtgxbqjdz.yjsjyjcjmrnymgrcjczgjmzmgxmmryxkjnymsgmzzymklfxmbdtgfbhcjykylpfmdxlqj",
  "jsmtqgzsjlqdldgjycalcmzcsdjllnxdjffffjczfmzffpfkhkgdpqxktacjdhhzdddrrcfqyjkqccwjdxhwjlyllzgcfcqd",
  "smlzpbjjplsbcjggdckkdezsqsckjgcgkdjtjllzycxklqscgjcltfpcqczgwbjcqsdjjbyjhsjddwgfsjgdkccctjlpjpkc",
  "gqjhzzljplgcgjjthjjyjzccmlzlyqbgjwmljkxzdznjqsyzmljlljkywxmkjlhskjgbmclyymkxjqlbmclkmdxxkwyxwslm",
  "lpsjqjcqxyqfjtjdxmxxllcrqbsyjbgwylxggbccxpjtgpepfgdjgbhbnsfjyzjkjkhxqfgqckfhygkhdgllsdjjxpqykybn",
  "qsxqnszswhbsxwhxwbczxdmndjblbkbbzklylxgwxjjwaqzmywsjqlcjxxjqwjeqxscwetlzalyyysdzpyqyscmtlshtzcfy",
  "cyxyljxdcjjagyslcllyyysglrqq.ldxzsccccadycjysfsgbfrlszqsbxxpsjwsdrckgjlgdkzjzbdktcsyqpyhstcldj.h",
  "mymcgxyzhjdctmhltxzxylamohyjcltyfbqqgbfbdfehtksqhzywwcnxxcdwhhwgyjlegwdmcwgfjhcsntfydolbywhqwesj",
  "pwnmlrydzsztxyqpzgcwxhnxpyxshmdqjgztdppbfyhzhhjyfdzwkgkzbldntsxhqeegzdylzmmzyjzkszxhhkhtxexxgyly",
  "apsthxdwhzydpxagkydxbynhxkd.jnmyhylpmgocslnzhkxxlbzzlbmlsfbhhgcgyyggbhscyajtdwlxtzqcwzydqdqm.gd.",
  "llszhlsjzwfjhqswscelqazynytlsxthazgkzzsdhlacqtwwcsgqqtddwzbcchyqzflxpslzygpzsznglydqtbdlxjtctajd",
  "kywnsyzljhhdzcwngyzyomhychhhxhjkzwsxhdyxlyscqydpclyzwmyp.kxyjlkzhtyhaxqsyshxasmchkdscrswjpwqsgzj",
  "lwwschs.hsqnhzsegndaqtbaalzzmsstdqjcdktccjaxplggxhhgoxzcxpdmmhldgtybysjmxhmrzplxjzckzxshflqxccdh",
  "xezfchzccdjtcjyxqhlxdhypjqxnlsyydzozjnhxqezysjyayxkypdghddxsppyzndlthrhxydpcjjhtcxmctlhbynyymhzl",
  "lhnxmylllpdcppxhmxdkycyrdltxjchhznxclcclylnzsxzjzzlnn.lghyqsnjhxyntttkyjpychhyegkcttwlgqrlggtgty",
  "gyhpyhylqyqgcwyqkpyyyttttlhyhlltyttsplkyzwgtwgpydqqzzdqxskcynmjjzzbxyqmjrtffbtkhzkbjdjjkdjjtlbwf",
  "zpbtkqtztgpdgntpjyfalqmkgxfdclzfhzclllladpmxdjhlcclgyhdzfgyddgcyyfgydxkssebdhykdkdkhnaxxybpbyyhx",
  "ccgabfqyjjdmljcsjzllpchbsxgjyndybyqspqwjlzksddtaccbkzdszypjzqsjnkktknjdjgyepgtlfyqkasdntcyhblgdz",
  "hbbydmjrygkzyheyybcmcdtyfzjjfgcjpljhldwxjjkytcyksssmtwcttqzlpbszdtwzxgzagyxtywxlhlcpbclloqmmzssl",
  "cmbjqsdzkydczxgqjdsmcytzqqlwzqzxssfpkdfqmddzdsddtdwfhtdyzjaqjqktpbdjyyxtljhdrqxlxhaydhrjlklytwhl",
  "lrllrcxylbwsrszzsymkzzhhkyhxksmcsyzgcjfbzbsqlfcxxxnxkxwymsddyq.ggqmmyhcdcttfgyyhgsttttbykjdhkyjb",
  "elhdypjqnfxfdqkzhqksbyjtzbxhfdxbdaswhawajldyjsfhbldnndnqjtjnchxfjsrfwhzfmdrfjyhwzpdjkzyjymfcjzny",
  "nxfbytfyfwygdbnzzzdnytxyemmqbsqehxfzmbmflzzsrsymjgsxwzjsprydjsjgxhjjdljjynzzjxhgjkymlpeyycsysgqz",
  "swhwlyrjlpxslcxmfsmwkcctnxnynpnjszhdzeptmmwywayysywlxjqzqxzdclaeelmcpjpclwbxsqhfwwtffjtnqjhjjdxh",
  "wlbycnfjlnlkyyjldxhhycstdywncjtxywdrmdrqhwqcmfjdpzmhmayxjwmyzqsxdlmrspwwchajbxtgcypxyyrrclmpamgk",
  "qjszyjrmyjsnxtplnbappypylxmyzkynldgyjzczhnlmzhhanqmpgwqtzmxxmllhgdzxyhxkrxycjmffjyhjfsbssqlhxndy",
  "cannmtcjcyprrnytyqnyymbmsxndlylysljnlqyshqmllyclzjjjkymzcsfbzxxmstbjgnxyzhlsnmcqscyznfzlxbrnnnyl",
  "mnrtgzqysatswryhyjzmzdhzgzdwybsscskxsyhytsxgcqgxzzbhyxjscrhmkkbsczjyjymkqhzjfnbhmqhysnjnzybknqmc",
  "jgqhwlsnzswxkhljhyybqcbfcdsxdldspfzfskjjzwzxsddxjseeegjscssmgclxxhwwyllylwwwgydkzjgggtggsycknjwn",
  "jpcxbjjtqtjwdsspjxzxnzxwmelptfsxtllxcljxjjljsxctnswxlahhlyqrwhsycsqrybyaywjejqfwqcqqcjqgxaldbzzy",
  "jgkgxpltqyfxjltpadkyqhpmatldpdzkxmtxybhblefxdleegqdymsawhzmlftwyqxlyjzljeeyxbqqffnlyxrdsctgjgxyw",
  "lkllxqkcctlhjlqmkkcgcyygllljdzgydhzwxbysjbzjdzgyzzhywyfqytysdzyezzlymhjjhtsmqmyzlkyywzcsrkqyqltc",
  "xwcdrjklwsqzwbdcqyncjsrszjlkcdcdtlzzzacqqwzddxyplxcbqjylzlllqdtzjgyjyjzyxnyyynxjxjgdazwyrdljyyyr",
  "jlglldhxjcykywnqcclddnyyykyckczhjxcclgzqjgjwggcqqjysbzzhyjxj.xjfzbsbdsfnsfpzxhdwztdmpptflzzbzdmy",
  "ypqjrsdzsqzsqxbdgdpzswdwcsjzgmzhzzmwwfybpdgphtmjthzsmmbgzmbzjcfzhfzbbzmqcfmbcmcjxlgpnjbbxgyhyyjg",
  "ptzgzmqbqdcgybjxlwzkydpdymgcftpfxyztzxdzxtgkmtybbclbcaskytssqyymscxfjeglsllszbqjjjaklyldlycctsxm",
  "cwfgkkbqxlllljyxtyltyxytdpjhnhgnkbyqnfjyyzbyyessessgdyhfhwtcjbsdzjtfdmxhcnjzymqwsrxjdzjqpdqbbsdj",
  "ggfbkjbxdgjhmgwjjjgdllthzhhyyyyyhsxwtyyyccbdbpypzyccztjpzywcbdlfwzcwjdxxhyhlhjczxjtcclcdpxdjczcz",
  "lyxjjsjbhfxwpywxzptdzzbdccjhjhmlxbjxxbylrddgjrrctttgqsczwmlfytmwzcwjwxjywczksbzqccttqnhxnkxxkhkf",
  "htswoccjybcmpzzyjbnnzpbtghcdlscddydyfjpxyngfxbyqxcbhxcbsstyzdm.ysnxsxlhkmzxlthdhkghxjsshqyhhcjyx",
  "glhzxcsnhekdtgqxqypkdheqtykcnymyyypkqystkxzlthhqtbyqhxbmyhsqckwwyllhcnylnneqxqwmcfbdccmljggxdqkt",
  "lxkgnqcdgzjwyjjlxhhqtttnwchhxcxwheszjydjccdbqcdgdnyxzdhcqrxcbmztqcbxwgqwytbxhmbymykdyecmqkyaqyng",
  "ycslfykkqgyssqyshjgjcnxkzycxsbkyxhyylstycxqthysmgscpmmgcccccmtztasmgqzjhklosqylswtmqsyqkczljqqyp",
  "lcycztcqqpbbqjzclpkhqdyyxxdtdddsjcxffllchqxmjlwcjcxtspycxndtjshjwxdqqjckxyamylsjhmlalygxcyydmamd",
  "jmlmcznnyybzkkyflmchcmlhxrcjjhsylnmtjgzzgywjxsrxcwjgcqhqzdqjdzjjzkjkgdzqgjjyjylhzhhcdqhhhestmhlf",
  "sbdjjyyshfyssczqlpbdrfrztzdkwkgsccgkwdqzrkmsynbcrcqbjyfaxpzkedzcjykbcjwgyjbqdzywnyszptdkzpfpbazt",
  "klqyhbbzpnbptyzzybhnydcpjmmcycqmzjbzzdcmnlfpbplngqjtbttnjzpzbbdnjkljqylnbzqhksjznggqsczkcxchpzsn",
  "bcgzkddzqanzgjkdntlzldwjljzlywtxndjzjhxyatncbgtzcsskmnjpjytsrwxcpjwjjtkctzplbhsnjzsyjbwbzyzlstls",
  "bjhdwwqpslmmbbjdwajyzccjtbnnrzwqxcdslqgdsdpdzhjtqqpsqlyyjzlgnhszlctcbjtktyczjtqkbpjlgmjzdmxsgpyn",
  "jkjjyyknhrcwszxmtncszzyxybyhyzaxywkcjdllckjjtjhgcxdxyqyczbywblwqcglzgjgqrqcczssbcrbcskydznljsqgx",
  "ssjmecnstjtpbdlthnwhqwqtzexnqczgwesgssbybstscsjccgbfsdcszlccglllzgczqthcnmjgyzaznmckcmtjmmzckbjy",
  "gqljyjppldxrgzyxccsnhshgdznlzhzjjcddcbcjslbfqbczztpqdnhxljcthqwjgylnlszzpcjdscqqhjqkdxjpbajyemsm",
  "jtzdxlcjyryynhjbngzjkmjxltbsllrtpylcsznxjhllhyllqqzqljymrcwcxsljmczltzldwdjjllnzggjxppskyggggbfz",
  "pdkmmghcxmcedxjmcjsdycabxjdlnbcddygskydjtxdjjyxmsaqazdcfslqxyjsjzdlblxxwxqqzbjzlfbblylmdsljhxjyz",
  "jwtdjcyfqzqzzdzsxzzqlzcdzfchwspympqzmlpplffxjjnzzylsj.yqzfpfzksywjjjhrdjzzxtxxglghtdxcskyswmmtcw",
  "ybazbjkshfhgcxmhfqhyxxyzftsjyzbxyxpzlchmzmbxhzzssyfdmncwdabazlxktzshhxkkjjzjsthygxsxyyhhhjwxkzxs",
  "sbzzwwhhc.tzzzpjxsnxqdjgzyzawllcwxzfxgyxyhxmkyyswsqmnlnaycyspmjkhwcqhylajjmzxhmmcnzhbhxclxtjpltx",
  "yjhdyylttxfszhyxxsjbjyayrsmxyblckdlyhlxrlnllstyzyyqygyhhsccsmcctzcxhyqfbyyrpfflfqtntszllzmhwtcjq",
  "yzwtllmlmpwmbzss.zrbpdddlgjjbxccsrzqqwgwcsxfwzlxccrbtdzmcyggddqsgtjmwljmymmsyhfbjdgyxccpshxczcsb",
  "sjwjgjmpmwaffyfnxhydxzylremzgzcyhsszdlhjcsqfzxxkptxzgxjjgbmxyysnbtdlbnlhbfzdcyfbmgqrrmsszxysgtzn",
  "nyddzcdgbjafjbdknzblcsszpfgzycjszlmlrzzbzzldl.ylysxsqcqlyxzlsgkbrxbrbzcxcxzjzeeyfgklzlyyhgysgzlf",
  "jhgtgwkraaqtzkzqtsshjjxdcmz.yjlzyrzdqqhgjzxsscbtgjbbfrtjxllfqwjgslqtymblpzdjtzagbdhzzebgjhwnjtjx",
  "lksqfsmwlqdqysjtxkrscfwjlbxfdzlljtllqblcqmqqcgcdfpbbhzczjlpyygjdtgwdqfczqyyyqysrclqzfklzzzgffcqn",
  "wglhjycjjcclqzzejbjzzbpdccmhjgxdqdgdlzj.fgpsytsdyfhwdjzhysxyycjcyhzwpbygxrylybhkjksfxtjjmmchhllt",
  "nyymsxxyzpyjjycsyzwmdjjkqyrhllqxpsgtlwycljscbxjyzbnmlrgjjtyzbsyzmsjyjhgfzqmsyxrszcwtlrtqzsstkxgq",
  "ggsptgcdnjsgcqcqhmxggztqydjkzdlbzsdglhyqgggthsscpyhjhhgnygkggcmjdzllcccxqsftgzslllmlcskctbljzzsz",
  "mmnytpzsxqhjcjyqxyexzqzcpshgzzysxcdfgmwqrllqxrfztlysdctmjcsjjdhjnxtnrzczfqrhqgllgcxszzjdjlxcytsj",
  "tlnyxhszxcgjzyqpylfhdjsbpcczgjjjqzjqdybssllcmyttmqtbhjlnnygkynqyqmzgcjkpdcgmyzhqllsllclmholzgdyl",
  "fzsljcqzlylzcjeshnyllqxgjxlyjyyyxnbcljsswcqqcjyllcldqyllzllbnylgqchxyyqoxccqkyjkxhyklksxeqqxcqkk",
  "kkcsgyxxyqxygwtjohthxpxxxsshcyeychzzcbwqbbwjqcscszsslzylgdesjzmmymcytsdsxxscjpqqsqylyfzychdjdzyw",
  "cbtjsycjhcyddjlbdjjsodzyqysqkxxdhhgqjyohdyxwgmmmajdybbbppbcmhcbljzsmtxerxjmhqdstpjdcbssmsssthjts",
  "lmmtrcplzszmlqdsdmjmqpnqdxcfynnfsdqqyxhyaykqyddlqyyysszbydslntfjtzqbzmchdhczcwfdxtmqqsphqwwxsrgj",
  "cwtjtjzqmgwjjrjhttjbbgwzfxjhnqfxxqywyyhyscdydhhqmnmtmmchbszppzzgpmzfollcfwhmmsjzttthlmcffytzzgzy",
  "skjjxqdjzqphmbzclyghgfmshpcfzsnclpbqsnjszslxjfpmtyjygbxlldlxpzjypjyhhzcywhjylsjexfsszywxkzjllady",
  "mlymqjpwxxhxsktqjezrpxxzghmhwqpwqlyjjqjjzszcfhjlchhnxjlqwzjhbmzyxbdhhypylhlhlgfwlcfyytlhjjcjmscb",
  "xstkpnhjxsntyxxtestjctlsslstdlllwwyhdhrjzsfgxssyczykyhtdhwjslhtzdqdjzxxqggyltzphcsqfzlnjtclzpfst",
  "pdxnylgmjllycqhynsbchylhqyqtmzybbywrfqykjsyslzdyjspxyyssrhzjnyqtqdfzbwwdwwrxcwhgyhxmkmyyyhmsmzhn",
  "gcepmlqqmtcwctmhpxjpjjhfxyyzsjzhtybmstsyjdtjjqytlhynbyqzlcxcnzwsmylkfjxlwgbypjgtysylymzcktdwlgsm",
  "zsylmpwlzwxwqzssaqsyxyrhssntsrapccpwcmgdhhqzdzxfjhgzttsbjhgyhlzysmyclllxbtyxhbbzjkssdmalhhycfygm",
  "qypjycqxjllljgclzgqlycjcctotyxmtmshllwcgfxymzmktpszzzxhkcyslctyjcyhxsgyxckxlzwpyjpdhjwpjpwsqqxlx",
  "xdhmrslzcyzwstcxkystzshbsccstplwsscjchjlcgcjssphylhfhhxjsxallnylmzdhzxylsxlwzyhcldyahzcmgdyspjtq",
  "jzlngjfsjshctsdszlblmssmnyymjqbjhrcwtyydchqljapzwbgqybkfcmjdlzllyylszydwhxpsbcmljpscgbhxlqhyrljx",
  "ysdxhxzlldfhlslymjljyflyjycdrjlfsyzfsllcqyqfgjyhysclylmstdjcyhbzllnwlxxygyyhbmgdhxxhhlzzjyxczzzc",
  "yqzfnjwpylcpkpyypmclqkdgxzggwqbdxzzkzfbxxlzxjtpjpttbytszzdwslchzhsltjxhqlhyxxxywzyswdmzkhlxzxzpy",
  "hgchkjfsyhztjrlxfjcptztwhplsxfcrhxshxkyxxyhzjdxjwylhyhmjdbflkhtxcwhcfwjcfpqrxqxcyyyjygrpxgscsxng",
  "qchkzdxhflxxhjjbyzwtsxnncyjjymswzjqrmhxzwfqsylzjzgbhynshbgttcsebhxxwxwhxxyxxsqyxmlywrgyqlxbbcajs",
  "ylpsytjzyhyzawlhorjmksczjxxxyxchcytryxqjddsqfslyldsffyxlmtyjmzjyyyxltzcsxqzlhzxlwyxzhdnlxxkxjcdy",
  "hlbrlmbrllaxksllljlxxxlycrylcjcgqcmtlzllcyzzpzpcyawhjjfybdyyzsepckzdqyqpbpcjpdcyzbdbbcyydycnnpjm",
  "tmlrmfmmgwygbsjgyksmdqqqztxmkqwgxllpjgtbqcdjjqfpkjkcxbljmswmdtqjxldlppbxcwkcqqbfqjczagzgmykfhyyh",
  "zykndkzmbpjcspxthlfpnyygxjdbkxnhhjhzjxssrstldxskzysybmsjlxyslbzyslhxjpfxbqnbylljqkygzmcyzzwmccsl",
  ".lhzgwfwyxzmwcxtynxjhbyymcysbmhysmhdyshqyzchmjjmzcaahsfjbbhplxtylsxsdjgjdhkxxtmxnbhnmlngsltxmrhn",
  "lxqjxmzllyswqgdlbjhdcgjyqycmhwfwjybbbyjmjwjmdpwhxcldyapdfxxbcgjspckrsstzjmslbzzjfljjjlgxzgyxyxls",
  "zqkxbexyxhgcxbpldyhwecdwwcjmbtxchxyqxllxflyxlljlssfwdpzsmyjclmswtczbchqekcqbwlcgydblqppqzqfjqdjh",
  "ymmcxtxdrmjwrhxcjzclqxdyynhyyhrslsrsywwzjymtltllgzccjzyabsckzcjyccqljsqxalmzyyyzlwdxzxqdllqshgpj",
  "fjljhjabcqzdjgthhsstcyjfbswzlxjxrwgldlzrlzqtgsllllzlymxqgdzhgbdbhhpbrlw.x.bpfdwo...hlypcbjcc.dwb",
  "zpbzz.cyqxldomzblzwpdwyygdstthcsqsccrsssyslfybbntyjszdfndpthtzzmbbmxlcmyffgtjjqwbtmdpjwdnlbzcmmc",
  "zgbdclqlpyfhssmjylsdchdzjwjcctljcldtljjcpddpjdssdynndbjlggjzxsxnlycybjjqxcbylzcfzppgkcxzdzfztjjf",
  "gsjxzbnzyjqttyjwhtyczhymdjxttmpxsblzcdwslshxybzgtfmlcjdacbbmgdewycyzcdszcyhflyctygwhkxyylsjcxgyw",
  "jcbhlcsnddbtzbsclyzczzssqdllmqyyhfllqllxfdyhabxggnywyypllsdldllbjcyxjzmlhljdxyyqytdlllbbgbfdfbbq",
  "bzzmdbjhgclgmjjpgaehhbwcqxaxhhhzchxyphjaxhbphjpgpzjqcqzgjjzzgddmqyybdzphyhybwhazyjhykfgdpfqsdlzm",
  "ljxjpgalxzdaglmdgxmmzqyxxdxppfdmmsshmpfmdmmkxksyzashdzkjscsmmzzzmsydnzzczxbplstmddnmxckjmztyymzm",
  "zzmjxhhdccjemxxkljstgwlsqlyjzllsjssdbpmhnldjczyhmxxhhzcjmdhxtkgrmxfwmckmwkdcksxqmmmfzzydkmsclcmp",
  "cgmwrpxqpzdsslcjkyxtmlgjyahzjgzqwcscxyhmmpmlkjxmhlmlgmxctkzmjjxszjsyszhsyjzjcdajzybsdqjzgwzkgxfk",
  "dmsdjlfmehkzqkjbeypzyszcdwyjffmzjykttdzzefmzlbnpplplpbpszalltylkckqzkgenqlhagxxydpxlhsxqqwq.kxkc",
  "lhyxxblyccwlymqysky.hlcjnszkpyzkcqcqljbdmdjhlasqlbydwqlwdgbqcryddztjybkbwszdxdtnpjdtctqdfxqqmgns",
  "eclstbhpkslctxxlpaydzklzygzcqapllkccylbqmqczqcljslqzdjxldthpjqdljjxzqdjyzhhzljcyqdyjppypeakjyrmp",
  "cbymcxkllzllfqpylllmbsgjcysslrsysqtmxyxqqzfdzrysyztffmzzsmzqhzssccmlyxwtpzgxzjgzgsjsgkddhtqggzll",
  "bjdzlcbchyxyzhzfywxytymsdbzzyjgtsmtfxqyxjscdgslnmdlrytzlryylxqhtxsrtzcgyxbnqqzfhykmzjbzymkbpnlyz",
  "pblmcnqyzzdsjzhjctshhyzzjrdyzhnfxglfxslkgjtctssyllgzrzbbjzzklpkbczyslxyqbjfbnjzzxcdwjzyjxzzdjjgg",
  "grsrjkmcmtjlsjywqs.yhqjsxpjbzzlsnshrnypjtwchklbsrjlcxwjqxqkysjycztlqzybbybwzjqdwgyzcytjcjxckcwdk",
  "kzhsgkdzywwyyjqyytcytdjlxwkcckklcclzcqqdzlqlcsfqchqhsfsmkzzllbjjzbsjhtsjdysjqjpdlzcdcwjkjzzlpycg",
  "mzwdjjbsjqzsyzyhhxcbbjydssddzncglqmbtsfcbfdzdlznfgfjgfsmptjqlmblgqcyyxbqkdjjqsrfkztjdhczklbsdzcf",
  "ytplljgjhtxzcsszzxstcygkgckgyoqxjplzbbbgtgyjdgczqszlbjlsjfzgkqqjcgyczpzqtldxrjxbsxxpzxhszyclwdsj",
  "jhxmfczpfzhqhqmqgkylyhtycgfrzgnqxclpdlbhcsczqlljblhbdcypczppdymtzsgyhckcpzjgslclnscdsldzxbmsdldd",
  "fjmkdjdhslzxlszqpqpgjllybdszgqlbzlslkyyhzttncjyqtzzfszqztlljtyyllqllqyzqlbdzlslyyzymdfszsnhlxznc",
  "zqzbbwskrfbcyzmthblgjpycnzcstlxshtzcyzlzblfeqhlxflcjlyljqcbzlzjghsstbrmhxzhjzclxfnbgxgtqjcztmsfz",
  "kjmssnxljkbhszxntnlzdntlmsjxgzjgjczxyhyhwrwwqnztnfjscpzshzjfyrdjsfscjzhjfzqzchzlxfxsbzqlzsgyftzd",
  "cszxzjbqmszkjrhxjzcgbjkhchgtjkjqglxbxfgdrdylxjxgdtsjxhjzjjcmzlcqsbtxhqgxtxxhxftsdkfjhzxjfjxrzcdl",
  "ljcqsqqzjwqxswqtwgwbzcgcllqzbclmqjtzgzxzxljfrmyzflxyszxxjkxrmjdcdmmyxbsqbhgzmwfwsgmxlzbyytgzyccd",
  "xyzxswg.yjyznbgpzjcqsyxcxrtfyzgrhztxszzthcbfclsyxzljqmzlmplmxzjssflbysmyqsxjzxrxsqzzzssljflczjrc",
  "rxhhzxqwdshjsjjhqcxjbdynsysrjbqlfxzzplmlxzkyxlxcjlcycrxzzlsdlllsjyhzxhyjwkjrwyhcpsgnrzlfzwfzznsx",
  "gxflzsxzzzbfcsyjdbrjkrdhhgxjljjtgxjxxstjtjxlyxqfcsgswmsbctlqzzwlzzkxjmltmjyhsddbxgzhdlbmyjfrzfsg",
  "clyjbpmlysmsxlszjqqhjzfxgfqfqbpxzgyyqxgztcqwyltlgwwwwhwlfsfgzjmgmgbgtjfsyzzgzyzaflsspmlbflcwbjzc",
  "ljjmzlpjjlymqdmyyyfbgygqzglxzdxqyxrqqqhsxxykqygjtyxfsfsllgnqcygycwfhcccfxbylybllzqxxxxxkqhhxshjz",
  "cfdsczjxcpzwhhhhhapylhalpqafyhxdyllkmzqgggddesrenzltzgchybpcscjjhclljtolnjpzljlhymheydydsqycddhg",
  "zpndzclzytllznteytgxlhslpjjbdgwxpcdntjcklkclwkllcasstknzdnqnttlyyzssssszzryljjkcgbhhcrxrzydgrgcw",
  "cgzhffbppjfzynakrgywyqpqxxfkjtszzxswzddfbbqtbgtzfznpzfpzxzpjszbmqhqcyxyldkljnypkyghgdcjxxeahpnzg",
  "ztzcmxcxmmjxnkszqnmnlwbwwxjjrhclstmcsjtjcxxtpcnpdtnnpglllzcjlspblpgkcdtnjnlyarszffjfqwdpgzdwmrzc",
  "clodaxnssnyzrestyjwjyjdbcfxnmwttbqlwstszgybljpxglbocbgpcbjftmxzljylzxcltpnclckxtfzjshcrxsfyszdkn",
  "tlbyjcyjllstgqcbxewzxbxklylhzlqzlnzcqwgzlgzjncjgcmnzzgjdjxtzjxycyycxtjyyxjjxsssjstssttppghtcsxwz",
  "dcsyfptfbchfbblzjclzzdbxgcxlqpxkfzflsyltywbmnjhskbmddbcysccldxycddqlyjjhmqllcsgljjsybpyyccyldjan",
  "tqjpwycmmgqyysxdhqmzhszxpftwwzqswqrfkjlxjqqyfbrxjhhfwjgzyqacmyfrhccybyqwlpexcczstyrltsdmqjykmbbg",
  "myyjprknnbbsxyxbhyzdjdnghpmfsgbwfzmfqmmbcmzdcjjlcnyxyqgmlrygqccyhzlwjgcjchgmcjjfyzzjhycfrrcmtzqz",
  "xhfqgdjxccjeaqcrjthpljlszdjrbcqhjdzrhxlyxjsymhzydwldfryhbbydtssccwbxglpzmlzztqsscpjmmxjcsjytycgh",
  "ycjwsnsxlpemwjnmkllswtlhyyy.cmmcwjdqdjzglljwjrkhpzggflccsczmcbltbhbqjxqdjpdjqtghglfqawbzyzjltstd",
  "hqhctcbchflqmpwdshyytqwcnztjtlbypbpdyyyxsqkxwyyflxxncwcsybmaelykkjmzzzbrxyaqjfljpfhhhxtzzxsgqqmh",
  "spgdzqwbwpjhzjdyscqwzkthssqlzyymysdzgrxckkhjlwpysyscsyzlrmlqsyljxbcstlhdqzpcycykpppnsxfyzjjrcemh",
  "szmsxlxglrwgcstlrsxbygbzgztcpldjlslylymdtmtzpalcxpqjcjwtcyyjlblxbzlqmyljbghdslssdmhmbdczsxwhamlc",
  "zcpjmcnhjyjnsygchskqmzzqdllkablwjqsfmocdxjrrlyqzhjmybyqlrhetfjzfrfksryxfjdwdsxxswsqjyslyxwjhsnlx",
  "yaxhbhawhhjcxwmyljcsqlkydttxbzskfdxgxsjhhsxxybssxdpyncmrptjzczenygcxqfjxkjbdmljcmqqxloxslyxxlyll",
  "jdzbtymhbfsttqqwlhogyblscalzxqlhtwrrqhlstmypyxjjxmqsjpnbryxyjllyqylthylqyfmlgljdmllhfzwkzhljmlhl",
  "jklj.tlqxylmbhhlnlsxqchxcfxxlhyhjjgbyzzkbxscqdjqdsxjzsygzhhmgsxcsymxfebcqwwrbpyyjqtyqcyjhqqzyhmw",
  "ffhzzfrjfcdbxndqyzpcykhjlfrzgppxzdbbgzqstlgdtylcqmgchhmfywlzyxkjlxpjhsywmqngqzmlzjnsqxjqsyjtcbeh",
  "sxfssfxzwfllbcyyjdytdthwzsfjmqqyjlmqsxlldttkhhybfpwdyysqqrnqwlgwdebdwcmygcdlkjxtmxmyjsxhybrwfymw",
  "frxyymxysctzzdfykmldhqdlwyqnlcryjtlpsxcqywlsbrrjwxhqybhtydnhhgmmywytzcsqmdssccdalwdtcpjpycllqzyj",
  "swxwzzmmglmxclmxczmxmzsqtzppjqblpgxjzhbljjhxcjsnxwcxsccdlxsjjdcqcxslqyclzxlzzxmxqrjmhrhzjphmfljl",
  "mlclqnldxzlllfypngjysxcqqdcmqjzzxhnpnxzmekmxxykyqlxsxtxjxyhwdcwdzhqyybgybcyscfgfsjnzdrzzjzxrzrqj",
  "jymcanhrjtldbpyzbstjhxxzypbdwfgzzrpymtjgxzqbyxmbbfcckrpqjbjegrzgyclkhzdxkknsjkcljspgyyzlqqjybzss",
  "qlllkjbcbktylcccdblcppfglgadtzjyqggkqttfcxbdkdxxhybbfytyhbclpdytgdhryrnjsbtcsnyjqhklllzslydxxwbc",
  "jqsbxbfjzjcjdzfbxxbrmlazgcsnclbjdstblfrz.swsbxbcllxxlzdjzsjpylyxyyfqf.fbhjjjgbygjpmmmmssczjmtlyz",
  "jxswxtyledqpjmygqzjgdblqjwjqllsdgjgygmscljjxdtygjqjqjcjzcjgdzdshqgsjggcjhqxsnjjzzbxhsgzxcxyljxyx",
  "yydfqqjhjfxdhctxjdrxysqtjxyefyyssyxjxncyzxfxcsyszxyyschshxzzzgzzzgfjdldylnpzgyjyztdqzpbxcbdztzcz",
  "yxxyhhscxshcggqhjhgxwsztmzmlhyxgebtclzkkwytjzrclekestdbcykqqsayxcjxwwgsbhjszsdhcsjkjcxswxfctynyd",
  "bzcczjqtzwjqdzzzqzljchlsbhbydxpdxshhezdxfptjqyzzahyaxncfzyyhxgnxmywxtzsjbdhhgymxmxqcxtsbcqsjyxht",
  "yylybcqlmmszmjzjllcogxzaajzyhjmchhcxzsxzdznleyjjzjbhzwzzsqtjpsxztdsxjjjznyazphhyysrnqdthzhayjyjh",
  "dzjzlswcltbzyecwcycrylcxnhzydzydyjdfrjjhtrsqtxyxjrjhojynxelxsfsfjzghpzsxzszdzcqzbydklsgsjhczshdg",
  "qgxyzgxchxzjwyqwgyhksseqzzndzfkwyssdclzstsymcdhjxxyweyxczaydmpxmdsxybsqmjmzjmtzqlpjyqzcgqhxjhhhx",
  "xhlhdldjkcfdwbsxfzzyyschtytyjbhecxhjkgjfxbhyzjfxhwhbdzfyzbcapnpgnydmsxhkhhmamlnbyjtmpxyjmcthjbzy",
  "fcgtyhwphftgzzezsbzegpbmdskftycmhbllhgpzjxzjgzjyjzsbbqsczzlzccstpgxmjsfdcczjzdjmcybzlfcjsazfgszl",
  "ybcwzzbyzdzypswyjgxzbdsysxlgzbzfygczxbzhzftpbgzgejbstgkdmfhyzzjhzllzzgjqzlsfdjsscbzgpdlfzfzszyzy",
  "zsygcxsntxchczxtzzljfzgqsqyxzjqccccdqcdxzjyqjccgxztdlgscxzsyjjjtcclqdqztqchqqjzyezzzpbkkdgfcjfzt",
  "ybqyqttyclmbdktjcpqzjdzfpjsbnjlgyjdxjdzqkzgqkxdlpzjtcjdqbxdjjjctcjnxbxcmslyjcqmtjjwwcjjnjnlllhjc",
  "wqtbzqqczczpzzdzyddcyzdzccjgtjfcdprntctjdcqtqndtjnplzbcllctdsxkjzqdpzlbznbtjdcxfczdbccjjltqjpldc",
  "gztbbzjcqdcjwynllzlzccdwllxwzlxrsntqjczxkjlsgdfqtddglrlajjtklymkqlldzytdyycygjwyxdxfrskstcdenqmr",
  "kqzhhqkdldazfkypbggpzrebzzykdqspegjjglkqzzzslysywyzwfqznlzzlzhwcgkypqgnpgblplrrjyxcccgyhsfzfwfzy",
  "wtgzxyljczwhxzjzblfflgskhyjdeyjhlpllllcygxdrzelrhgklzzyhzlyqszzjzqljzflnbhgwlczcfjwspyxzlzlxgccp",
  "zbllcxbbbbxbbcbbcrnnzccyrbbsyldcgqyyqxygmqzwtzydyjhyfwdehzdjywlccctlyjjcdedpzdztsy.jhdymbjnyjzlx",
  "tsstphndjxxbyxqtzqddtjtdyztgwscszqflshlglbczbhdlyzjyckwtydylbnydsdsycctyszyyebgexhqddwnygyclxtdc",
  "ystqmygzasccszzddlcclzrqxyyeljsbymxshztembblcyyllytdqyshymrqxkfkbfxnxsbychxbwjyhtqbpbsbwdzylkgzs",
  "kyghqzjhhxjxgnljkzlyycdxlfwfghljgjybxblybxqpqgztzplncybxdjyqydymrbesjyyhkxxstmxrczzywxyhybmcflyz",
  "hqyzmqxdbxbzwzmslpdmyckfmzklzcyqyczlhxfzlydqzpzygyjyzmdxdzfyfyttqtzhgspczmlccytzxjcytjmkslpzhysn",
  "wllytpzctzzcktxdhxxtqcyfksmqccyyazhtjpcylzlyjbjxtfnsljlynrxcylmmnxjsmybcsysslzyltjjgyldzdpqhfzzb",
  "lfndsqkczfhhhgqmrdsxycstxnqqjpyjbfcxdyqfbnxejdgyqbsrcnfyyqpghyjdyzxgrhtkyleqdzntsmgklbsgbpyszbyd",
  "jzsstjcstxzbhbscsbzczptqfzmqflypybbjgszmnxdjmtsyskkbjtxhjcelbsmhyjzcxtmljsxrzzqscxxqptzxmkygxxjc",
  "ljprmyygadyskqlsadhrskqxzxztcghztlmlwxybwsycdbhjhcfcwzsxhwtkzlxqshlyczjxemplprcgltbzztlzjcyjgdts",
  "lklpllqpjmzpapxyzlaktkdnczzbncctdqqzjyjgmctxldgcszlmlhbglkfbnwzhdxphlfmkyclgxdtwzfrjejctzhydxyks",
  "hwfzcqshknmqqhtchymjdjskhxdjzbzzxympajqmcdbxlsklyynwrtsqgscbpdbsgzwyhtlkssswhzzlyytnxjgmjszsxfwn",
  "lsoztxgxlsammlbwldscyaakqcqstmycfjbslxclzjclxxksbzqzlhjphqplsxscgslnhpsfqqxtxjjzlqldxzjjzdyydjnz",
  "ptfcdskjfsljhylzqjzlbthydgdjfdbyazxdzhzjnhhqbygnxjjqczmlljzkspldsclbblxklelxjlbjycxjxgcnlcqplzlz",
  "njtzljgyzdzpltqcssfdmnycxgbtjdcznbgbqyqjwgkfhdnbyqzqgbkpbbyzmtjdytblsqmbsxtbnpdxklemyycjynzctldy",
  "kzzxtdxhqshdgmzsjycctayrzlpwltlkxslzcggexclfxlkjrtlqjaqzncmbqdkkcxglczjzxjhptdjjmzqykqsecqzdshha",
  "dmlzfmmzbgntjnnlhbyjbrbtmlbyjdzxltjlpldlpcqdhlhzlycblcxzcjadjlmzmmsshmybhbskkbhrsxxjmxsdznzpxlbb",
  "rhgggfchgmsklltsjyycqlcskywyehywhbhqywbawykqldq.tntkhqcgdqkcgpkshcpdhtwtmssyhbwcrwxhjmkmzngwtmlk",
  "fghkjyldyycxwhyeclqhkqhttqhhffldxqwytyydesbpkyrzpjfyyzjceqdzzdlattbbfjllcxdlmjsdxegygsjqxcwbxssz",
  "pdyzcxdnyxpfzqdlyjccpltxlsxyzyrxcyysdylwwndsahjsyaydgywkaxtjzdaxysrltdpssaxfnejdxyzhlxlllzhzsjny",
  "qyqqxyjghzgjcyjchzlycdshhsgczyjgcllnyzjjyyxnfsmwfpylcyllabmddhwdxjmcxstzpmlqzhsfhzynstlldywlslxh",
  "ymmylmbwwkyxyadtxylldjpybpwfxjmmmllhafdllaflbhhhbqqltzjcqjjdjtffkmmmpymhygdcqrddwrqjxnbysnmzdbxy",
  "tbjhpybygtjxaahgqdqtmystqjkbtsbkjldrbeqqhqmjjbdjwtgtbxpgbktlgqxjjjcdhxqdwjlhrfmqgwqhckryswgbtgyg",
  "bwsdwdwrfhwwtjjxxxjyzyslphyypayxhydqqxshxyxeskqhywbdddpplcjlhqeewjksyykdyplfjthkjltcyjhhjttpltzz",
  "cdlthqkcjqysteeywkyzyxxyysddjkllpwmcyhqgxyhcrmbxpllnqydqhxsxxwgdqbshyllpjjjthyjkyphthyyktyezyenm",
  "dshlcrpqfbgfxzbsbtlgxxjbswyysksflxlpplbbblbsfxfyzbsjssylpbbffffsscjdstzsxtryjcyffsytszbjtbctsbsd",
  "hrtjhbytcxyjeylxcbnebjdsysyhgsjcbxbydfzngenyhhthjhaxfwgcstbgxklstywmtmbyxjskzsxdyjrcytwxzfhmymcx",
  "lznsdjtxtxrycfyjsbsdyerxhljxbbdeynjghxgckgscymblxjmsznskgxfbnbbthfjaafxyxfpxmyfhdtzcxzspjrsywzdl",
  "ybbjtyqwqjpzypzjznjpzjlzdfysbttslmptzrtdxqsjehbzylzdhljsqmlhtxtjecxalzzspktlzkqqyfsygywpcpqfhqhy",
  "tqxzkrsgtgsqczlptxcdyyzssqzslxlzmacbcqbzyxhbsxlzdltcdjtylzjyytpzylltxjsjxhlbmytxcqrblzssfjzztnjy",
  "txmyjhlhpblcyxqjqqkzzscpzkswalqsplcczjsxgwwwygyatjbbctdkhqhkgtgpbkqyslbxbbckbmllxdzstbklggqkqlsb",
  "kkdfxrmdkbftpzfrtbbmferqgxkjpzsstlbzdpszqzsjdhljqlzbpmsmmsxlqqnhknblrddnhhdkddjcyygyfzgzlgsygmjq",
  "gkhbpmxyxlytqwlwgcpbmjxcyzydrjbhtdjyejshtmjsbyplwhlzffnypmhxqhpltbqpfbcwjdbygpnxtbfzjgsdctjshxea",
  "wzzylgtyybwjkgxghlfkxtjtmszsqynzggswqsphtlsskmclzxyszqqxncjdqgzdlfnskljcjllzlmzznhydsshthxzlzzbb",
  "hqzwwycrdhlyqqjbeyfsjxthsrxwjhwpslmssgzttyeyqqwrslalhmjtqjsmxqpjjzjxzyzkxbyqxbjxshzssfglxyxzxfgh",
  "kzszggylclsarjxhslllmzxelglxydjytlfbhbpnlyzfbbhptgjkwetzhkjjxzxxglljlstgshjjyqlqzfkcgnndjsszfdbc",
  "twwseqfhqjbsaqtgypjlbxbmmywxgslzhglzgnyfljbyfdjfrgsfmbyzhqfbwjsyfyjjphzbyyzffwodjrlmftmlbzgycqxc",
  "djygzyyyydytydwegazyhxjlzyyhlrmgrjxzclhneljjthtbwjybjjbxjjtjteekhwslzplpsfazpqqbdlqjjtyyqlyzkdks",
  "qjyyjzldqcgjqyzjsycmraqthcejmbctyhypkmhycwjdcfhyyxwshctxrljgjshccyyyjltkttytmxgtcjtzayyoczlylbsz",
  "ywjytsjyhbyshfjlygjxxtmzyyltxxypzlxyjzyzyypnhmymdyylblhlsyygqllnjjymsoycbzgdlyxylcqyxtszegxhzglh",
  "wbljheyxtwqmakbpqcgyshhehqcmwyywljyjhyyzlljjylhzyhmgsljljxcjjyclycjpcpcqzjmmylcjlnqljjjlxxjmlszl",
  "jqlycmmhcfmmfpqqmfxlqmcffqmmmmhmznfhhjgtthhkhslnchhyqdxtmmqdcydyxyqmyqylddcyyydazdcymzydlzfffmmy",
  "cqcwzzmabtbyctdmndzggdftypcgcyttssffwbdtzqssystwjjhjytsxxylbyqhwwhxezxwznnjzjzjjqjccchyyxbzxccyj",
  "tllcqxynjycywcynzzqyyyewyczdcjycchyjlbtzkycqwlpgpyllgkdldlgkgqbgychjxy",
})

local POLY_INIT = {
  [0x4E58]="cs", [0x4EF0]="ay", [0x4F20]="cz", [0x4F3A]="cs", [0x4F3D]="gj", [0x4F5B]="bf",
  [0x4F97]="dt", [0x4FA7]="cz", [0x4FBF]="bp", [0x5179]="cz", [0x5228]="bp", [0x5319]="cs",
  [0x5352]="cz", [0x5382]="ch", [0x53A6]="sx", [0x53C2]="cs", [0x53E8]="dt", [0x5401]="xy",
  [0x5413]="hx", [0x5475]="hk", [0x5496]="gk", [0x54AF]="gk", [0x54B3]="hk", [0x54CF]="gh",
  [0x552C]="hx", [0x5632]="cz", [0x5708]="jq", [0x5821]="bp", [0x58F3]="kq", [0x5947]="jq",
  [0x5951]="qx", [0x5B9B]="wy", [0x5BBF]="sx", [0x5C04]="sy", [0x5D4C]="kq", [0x5DF7]="hx",
  [0x5F1F]="dt", [0x5F39]="dt", [0x5FB5]="cz", [0x6076]="ew", [0x6109]="ty", [0x6298]="sz",
  [0x62A2]="cq", [0x62D7]="an", [0x63BA]="csx", [0x63ED]="jq", [0x6512]="cz", [0x66DD]="bp",
  [0x66FE]="cz", [0x6710]="qx", [0x6805]="sz", [0x6816]="qx", [0x6821]="jx", [0x690E]="cz",
  [0x6B96]="sz", [0x6C64]="st", [0x6CBE]="dz", [0x6CC4]="xy", [0x6CCA]="bp", [0x6D1E]="dt",
  [0x6D2E]="dt", [0x6DA1]="gw", [0x70AE]="bp", [0x723F]="cp", [0x730E]="lq", [0x7387]="ls",
  [0x7538]="ds", [0x755C]="cx", [0x76D6]="gh", [0x7701]="sx", [0x77DC]="gj", [0x77F3]="ds",
  [0x7985]="cs", [0x79D8]="bm", [0x7A3D]="jq", [0x7C98]="nz", [0x7EA4]="qx", [0x7F62]="bp",
  [0x7F8A]="xy", [0x8180]="bp", [0x827E]="ay", [0x839E]="gw", [0x8513]="mw", [0x85CF]="cz",
  [0x86A3]="gz", [0x86C7]="sy", [0x86E4]="gh", [0x8721]="lq", [0x884C]="hx", [0x89E3]="jx",
  [0x8C03]="dt", [0x8D3E]="gj", [0x8E74]="cj", [0x8F67]="yz", [0x8F9F]="bp", [0x91CD]="cz",
  [0x957F]="cz", [0x9642]="bp", [0x964D]="jx", [0x9889]="jx", [0x98DF]="sy", [0x9F9F]="gj",
}

-- ---- fast percent-encoding lookup tables ----------------------------------

local ENC_LUT = {}
local DEC_LUT = {}
for b = 0, 255 do
  local ch = string.char(b)
  local hex = string.format("%02X", b)
  ENC_LUT[ch] = "%" .. hex
  DEC_LUT[hex] = ch
  DEC_LUT[string.lower(hex)] = ch
end

local function url_encode(text)
  if type(text) ~= "string" or text == "" then return "" end
  return (text:gsub("[^%w%-_%.~]", ENC_LUT))
end

local function url_decode(text)
  if type(text) ~= "string" or text == "" then return "" end
  return (text:gsub("%%(%x%x)", DEC_LUT))
end

local function decode_fields(text)
  local fields = {}
  if type(text) ~= "string" then return fields end
  local body = text
  if body:sub(1, 11) == "\30PIMECLIP1" then
    local amp = body:find("&", 12, true)
    body = amp and body:sub(amp + 1) or ""
  end
  for pair in body:gmatch("[^&]+") do
    local eq = pair:find("=", 1, true)
    if eq and eq > 1 then
      fields[pair:sub(1, eq - 1)] = url_decode(pair:sub(eq + 1))
    end
  end
  return fields
end

local FIELD_ORDER = {
  "op", "id", "kind", "sub", "text", "preview", "text_file", "html_file",
  "rtf_file", "files_file", "image_file", "thumb_file", "color", "app",
  "app_path", "note", "url", "url_title", "ocr", "img_w", "img_h", "fc",
  "time", "bytes", "use", "pinned", "missing", "ids", "action", "title", "tc",
}
local FIELD_SEEN = {}
for _, k in ipairs(FIELD_ORDER) do FIELD_SEEN[k] = true end

local function encode_fields(fields, sentinel)
  local parts = {}
  local function add(key)
    local value = fields[key]
    if value == nil or value == "" then return end
    parts[#parts + 1] = key .. "=" .. url_encode(tostring(value))
  end
  for _, key in ipairs(FIELD_ORDER) do
    add(key)
  end
  for key in pairs(fields) do
    if not FIELD_SEEN[key] then add(key) end
  end
  return (sentinel and "\30PIMECLIP1&" or "") .. table.concat(parts, "&")
end

local function n(fields, key)
  local value = tonumber(fields[key])
  if not value or value < 0 then return 0 end
  return math.floor(value)
end

local function invalidate_entry(entry)
  entry._search = nil
  entry._inits = nil
  entry._poly = nil
  entry._label_on = nil
  entry._label_off = nil
  entry._json = nil
end

local function entry_from_fields(fields)
  return {
    id = fields.id or "",
    kind = fields.kind or "text",
    sub = fields.sub or "plain",
    text = fields.text or "",
    preview = fields.preview or "",
    text_file = fields.text_file or "",
    html_file = fields.html_file or "",
    rtf_file = fields.rtf_file or "",
    files_file = fields.files_file or "",
    image_file = fields.image_file or "",
    thumb_file = fields.thumb_file or "",
    color = fields.color or "",
    app = fields.app or "",
    app_path = fields.app_path or "",
    note = fields.note or "",
    url = fields.url or "",
    url_title = fields.url_title or "",
    ocr = fields.ocr or "",
    img_w = n(fields, "img_w"),
    img_h = n(fields, "img_h"),
    file_count = n(fields, "fc"),
    time = n(fields, "time"),
    bytes = n(fields, "bytes"),
    use = math.max(1, n(fields, "use")),
    pinned = fields.pinned == "1",
  }
end

local function truncate_utf8(text, limit)
  if type(text) ~= "string" or #text <= limit then return text or "" end
  local cut = limit
  while cut > 0 do
    local byte = text:byte(cut + 1)
    if not byte or byte < 0x80 or byte >= 0xC0 then break end
    cut = cut - 1
  end
  return text:sub(1, cut)
end

local function meta_fields(entry, tc)
  local ocr_short = (entry.ocr and entry.ocr ~= "") and truncate_utf8(entry.ocr, 600) or ""
  return {
    id = entry.id, kind = entry.kind, sub = entry.sub,
    preview = entry.preview, text_file = entry.text_file,
    html_file = entry.html_file, rtf_file = entry.rtf_file,
    files_file = entry.files_file, image_file = entry.image_file,
    thumb_file = entry.thumb_file, color = entry.color,
    app = settings.source_app and entry.app or "",
    fc = entry.file_count > 0 and entry.file_count or nil,
    time = entry.time > 0 and entry.time or nil,
    bytes = entry.bytes > 0 and entry.bytes or nil,
    use = entry.use,
    pinned = entry.pinned and "1" or "",
    note = entry.note, url = entry.url, url_title = entry.url_title,
    ocr = ocr_short,
    img_w = entry.img_w > 0 and entry.img_w or nil,
    img_h = entry.img_h > 0 and entry.img_h or nil,
    tc = tc,
  }
end

local function cached_label_of(entry, tc)
  if tc and tc ~= "" then
    return encode_fields(meta_fields(entry, tc), false)
  end
  if settings.source_app then
    if not entry._label_on then
      entry._label_on = encode_fields(meta_fields(entry, nil), false)
    end
    return entry._label_on
  else
    if not entry._label_off then
      entry._label_off = encode_fields(meta_fields(entry, nil), false)
    end
    return entry._label_off
  end
end

-- ---- store with coherent in-memory cache ----------------------------------

local function load()
  if cached_history ~= nil then
    return cached_history
  end
  local raw = pime.store.get(KEY)
  if type(raw) ~= "string" or raw == "" then
    cached_raw = ""
    cached_history = {}
    return cached_history
  end
  local decoded = pime.json.decode(raw)
  if type(decoded) ~= "table" then
    cached_raw = raw
    cached_history = {}
    return cached_history
  end
  local history = {}
  for _, item in ipairs(decoded) do
    if type(item) == "string" then
      history[#history + 1] = {
        id = "legacy-" .. #history, kind = "text", sub = "plain",
        text = item, preview = item, time = 0, use = 1, pinned = false,
        text_file = "", html_file = "", rtf_file = "", files_file = "",
        image_file = "", thumb_file = "", color = "", app = "", app_path = "",
        note = "", url = "", url_title = "", ocr = "",
        img_w = 0, img_h = 0, file_count = 0, bytes = #item,
      }
    elseif type(item) == "table" and type(item.text) == "string" then
      local entry = item
      entry.kind = entry.kind or "text"
      entry.sub = entry.sub or "plain"
      entry.preview = entry.preview or entry.text
      entry.id = entry.id or ("legacy-" .. #history)
      entry.use = entry.use or 1
      entry.pinned = entry.pinned == true
      entry.note = entry.note or ""
      entry.url = entry.url or ""
      entry.url_title = entry.url_title or ""
      entry.ocr = entry.ocr or ""
      entry.image_file = entry.image_file or ""
      entry.thumb_file = entry.thumb_file or ""
      entry.text_file = entry.text_file or ""
      entry.html_file = entry.html_file or ""
      entry.rtf_file = entry.rtf_file or ""
      entry.files_file = entry.files_file or ""
      entry.color = entry.color or ""
      entry.app = entry.app or ""
      entry.app_path = entry.app_path or ""
      entry.img_w = entry.img_w or 0
      entry.img_h = entry.img_h or 0
      entry.file_count = entry.file_count or 0
      entry.bytes = entry.bytes or 0
      entry.time = entry.time or 0
      history[#history + 1] = entry
    end
  end
  cached_raw = raw
  cached_history = history
  return history
end

local function entry_json(entry)
  if not entry._json then
    entry._json = pime.json.encode({
      id = entry.id, kind = entry.kind, sub = entry.sub,
      text = entry.text, preview = entry.preview,
      text_file = entry.text_file, html_file = entry.html_file,
      rtf_file = entry.rtf_file, files_file = entry.files_file,
      image_file = entry.image_file, thumb_file = entry.thumb_file,
      color = entry.color, app = entry.app, app_path = entry.app_path,
      note = entry.note, url = entry.url, url_title = entry.url_title,
      ocr = entry.ocr,
      img_w = entry.img_w, img_h = entry.img_h, file_count = entry.file_count,
      time = entry.time, bytes = entry.bytes, use = entry.use,
      pinned = entry.pinned,
    })
  end
  return entry._json
end

local function save(history)
  local parts = {}
  for i = 1, #history do
    parts[i] = entry_json(history[i])
  end
  local encoded = "[" .. table.concat(parts, ",") .. "]"
  cached_raw = encoded
  cached_history = history
  pime.store.set(KEY, encoded)
end

-- ---- classification & secret handling -------------------------------------

local function looks_like_path(line)
  return line:match("^[A-Za-z]:[\\/]") ~= nil or line:match("^\\\\") ~= nil
end

local function classify_text(text)
  if type(text) ~= "string" or text == "" then return "plain" end
  local trimmed = text:match("^%s*(.-)%s*$") or text
  if trimmed == "" then return "plain" end
  if not trimmed:find("%s") and
     (trimmed:match("^https?://") or trimmed:match("^www%.[%w%-]+%.")) then
    return "url"
  end
  if trimmed:match("^[%w%._%+%-]+@[%w%.%-]+%.[A-Za-z][A-Za-z]+$") then
    return "email"
  end
  local lower_trim = string.lower(trimmed)
  if trimmed:match("^#%x%x%x$") or trimmed:match("^#%x%x%x%x$") or
     trimmed:match("^#%x%x%x%x%x%x$") or trimmed:match("^#%x%x%x%x%x%x%x%x$") or
     lower_trim:match("^rgba?%(%s*%d+%s*,%s*%d+%s*,%s*%d+") or
     lower_trim:match("^hsla?%(%s*%d+") then
    return "color"
  end
  local lines, paths = 0, 0
  for line in text:gmatch("[^\r\n]+") do
    lines = lines + 1
    if looks_like_path(line) then paths = paths + 1 end
  end
  if lines > 0 and paths == lines then return "path" end
  if (trimmed:sub(1, 1) == "{" and trimmed:sub(-1) == "}") or
     (trimmed:sub(1, 1) == "[" and trimmed:sub(-1) == "]") then
    if trimmed:find(":", 1, true) or trimmed:find("\"", 1, true) then
      return "code"
    end
  end
  if text:find("\n") and (text:find("{", 1, true) or text:find(";", 1, true) or
                          text:find("=", 1, true) or text:find("function ", 1, true) or
                          text:find("def ", 1, true) or text:find("#include", 1, true)) then
    return "code"
  end
  return "plain"
end

local function tag_of(entry)
  if entry.sub == "url" then return "网址" end
  if entry.sub == "email" then return "邮箱" end
  if entry.sub == "color" then return "颜色" end
  if entry.sub == "path" then return "路径" end
  if entry.kind == "files" then return "文件" end
  if entry.kind == "image" then
    if entry.ocr and entry.ocr ~= "" then return "图片·文" end
    return "图片"
  end
  if entry.kind == "rich" then return "富文本" end
  if entry.sub == "code" then return "代码" end
  return ""
end

local function is_secret(text)
  if type(text) ~= "string" or text == "" then return false end
  local lower = string.lower(text)
  if lower:find("api_key", 1, true) or lower:find("api-key", 1, true) or
     lower:find("apikey=", 1, true) or
     lower:find("access_token", 1, true) or lower:find("access-token", 1, true) or
     lower:find("refresh_token", 1, true) or
     lower:find("client_secret", 1, true) or
     lower:find("secret_key", 1, true) or
     lower:find("private_key", 1, true) or
     lower:find("-----begin ", 1, true) or
     lower:find("authorization: bearer", 1, true) then
    return true
  end
  return text:match("^%s*sk%-[%w_%-]+") ~= nil or
         text:match("^%s*gh[pousr]_[%w_]+") ~= nil or
         text:match("^%s*github_pat_[%w_]+") ~= nil or
         text:match("^%s*xox[baprs]%-[%w%-]+") ~= nil or
         text:match("^%s*AKIA[0-9A-Z]+") ~= nil or
         text:match("^%s*AIza[%w_%-]+") ~= nil or
         text:match("^%s*eyJ[%w_%-]+%.[%w_%-]+%.[%w_%-]+") ~= nil
end

local function mask_secret(text)
  if type(text) ~= "string" then return text end
  return (text:gsub("[%w_%-%.~%+/=]+", function(value)
    if #value >= 16 then
      return value:sub(1, 4) .. "…" .. value:sub(-3)
    end
    return value
  end))
end

local function preview(text, limit)
  if type(text) ~= "string" then return "" end
  local line = text:gsub("%s+", " ")
  line = line:gsub("^%s+", ""):gsub("%s+$", "")
  if #line > limit then
    line = truncate_utf8(line, limit) .. "…"
  end
  if line == "" then line = "（空白）" end
  return line
end

-- ---- pinyin-initial & multi-token search index ----------------------------

local function build_initials(source)
  local chars = {}
  local poly = nil
  local i = 1
  local len = #source
  while i <= len do
    local b1 = source:byte(i)
    if b1 < 0x80 then
      if b1 >= 65 and b1 <= 90 then
        chars[#chars + 1] = string.char(b1 + 32)
      elseif (b1 >= 97 and b1 <= 122) or (b1 >= 48 and b1 <= 57) then
        chars[#chars + 1] = string.char(b1)
      end
      i = i + 1
    elseif b1 >= 0xE0 and b1 < 0xF0 and i + 2 <= len then
      local b2 = source:byte(i + 1)
      local b3 = source:byte(i + 2)
      local cp = (b1 - 0xE0) * 4096 + (b2 - 0x80) * 64 + (b3 - 0x80)
      if cp >= 0x4E00 and cp <= 0x9FA5 then
        local idx = cp - 0x4E00 + 1
        local init = HANZI_INIT:sub(idx, idx)
        if init ~= "." then
          local pos = #chars + 1
          chars[pos] = init
          local alts = POLY_INIT[cp]
          if alts then
            if not poly then poly = {} end
            poly[pos] = alts
          end
        end
      end
      i = i + 3
    elseif b1 >= 0xC0 and b1 < 0xE0 then
      i = i + 2
    elseif b1 >= 0xF0 then
      i = i + 4
    else
      i = i + 1
    end
  end
  return table.concat(chars), poly
end

local function ensure_search_index(entry)
  if entry._search ~= nil then return end
  local full = table.concat({
    entry.text or "", entry.preview or "", entry.note or "",
    entry.app or "", entry.url or "", entry.url_title or "",
    entry.ocr or "",
  }, "\n")
  entry._search = string.lower(full)
  local compact = table.concat({
    entry.preview or "", entry.note or "", entry.app or "",
    entry.url_title or "", entry.ocr or "",
    truncate_utf8(entry.text or "", 512),
  }, " ")
  entry._inits, entry._poly = build_initials(compact)
end

local function match_initials_poly(inits, poly, token)
  local n_inits = #inits
  local n_tok = #token
  if n_tok > n_inits then return false end
  for start = 1, n_inits - n_tok + 1 do
    local ok = true
    for j = 1, n_tok do
      local pos = start + j - 1
      local want = token:byte(j)
      if inits:byte(pos) ~= want then
        local alts = poly[pos]
        if not alts or not alts:find(string.char(want), 1, true) then
          ok = false
          break
        end
      end
    end
    if ok then return true end
  end
  return false
end

local function token_matches(entry, token)
  if entry._search:find(token, 1, true) ~= nil then return true end
  if #token >= 2 and not token:find("[^a-z0-9]") then
    if not entry._poly then
      return entry._inits:find(token, 1, true) ~= nil
    end
    if entry._inits:find(token, 1, true) ~= nil then return true end
    return match_initials_poly(entry._inits, entry._poly, token)
  end
  return false
end

-- ---- history mutation -----------------------------------------------------

local function now_ms()
  local time_api = pime.time
  if not time_api or not time_api.wall_ms then return 0 end
  local ok, value = pcall(time_api.wall_ms)
  if ok and type(value) == "number" then return math.floor(value) end
  return 0
end

local function prune(history)
  local now = now_ms()
  local retention_ms = settings.retention_days * 86400000
  local write = 1
  local unpinned = 0
  for i = 1, #history do
    local entry = history[i]
    local expired = retention_ms > 0 and entry.time > 0 and
                    now > entry.time and now - entry.time > retention_ms
    if entry.pinned then
      history[write] = entry
      write = write + 1
    elseif not expired and unpinned < settings.max_items then
      history[write] = entry
      write = write + 1
      unpinned = unpinned + 1
    end
  end
  for i = write, #history do
    history[i] = nil
  end
  return history
end

local function remember(fields)
  local entry = entry_from_fields(fields)
  if entry.id == "" or entry.kind == "" then return end
  local probe = entry.text ~= "" and entry.text or entry.preview
  if entry.kind == "text" or entry.kind == "rich" then
    if is_secret(probe) then
      if settings.secret_mode == "skip" then return end
      entry.secret = true
    end
    if entry.sub == "plain" then entry.sub = classify_text(probe) end
    if entry.sub == "url" and entry.url == "" then
      entry.url = (probe:match("^%s*(.-)%s*$") or probe)
    end
    if entry.sub == "color" and entry.color == "" then
      entry.color = (probe:match("^%s*(.-)%s*$") or probe)
    end
  end
  if entry.preview == "" then
    entry.preview = preview(entry.text, settings.preview_chars)
  end

  local history = load()
  for i = #history, 1, -1 do
    local old = history[i]
    if old.id == entry.id then
      entry.pinned = entry.pinned or old.pinned
      entry.note = old.note ~= "" and old.note or entry.note
      entry.url_title = old.url_title ~= "" and old.url_title or entry.url_title
      entry.ocr = (entry.ocr == "" and old.ocr and old.ocr ~= "") and old.ocr or entry.ocr
      entry.use = math.max(entry.use, old.use)
      table.remove(history, i)
    end
  end
  table.insert(history, 1, entry)
  prune(history)
  save(history)
end

local function find_entry(history, id)
  if not id or id == "" then return nil end
  for i, entry in ipairs(history) do
    if entry.id == id then return i end
  end
  return nil
end

-- ---- filtering / list -----------------------------------------------------

local function kind_of(entry)
  if entry.kind == "image" then return "image" end
  if entry.kind == "files" then return "files" end
  if entry.sub == "url" and settings.tabs_links ~= false then return "url" end
  if entry.kind == "rich" then return "text" end
  return "text"
end

local function parse_query_tokens(query)
  if type(query) ~= "string" or query == "" then return {} end
  local q = query
  if q:sub(1, 1) == "/" then q = q:sub(2) end
  q = string.lower(q)
  local tokens = {}
  for tok in q:gmatch("%S+") do
    tokens[#tokens + 1] = tok
  end
  return tokens
end

local function tab_matches(entry, filter)
  if filter == 5 then return entry.pinned == true end
  if filter == 2 then return entry.kind == "image" end
  if filter == 3 then return kind_of(entry) == "url" end
  if filter == 4 then return kind_of(entry) == "files" end
  if filter == 1 then return kind_of(entry) == "text" end
  return true
end

local function query_matches(entry, tokens)
  if #tokens == 0 then return true end
  ensure_search_index(entry)
  for i = 1, #tokens do
    if not token_matches(entry, tokens[i]) then return false end
  end
  return true
end

local function filtered_and_counts(history, query, filter)
  local tokens = parse_query_tokens(query)
  local pinned, rest = {}, {}
  local c0, c1, c2, c3, c4, c5 = 0, 0, 0, 0, 0, 0
  for _, entry in ipairs(history) do
    if query_matches(entry, tokens) then
      c0 = c0 + 1
      local k = kind_of(entry)
      if k == "text" then c1 = c1 + 1
      elseif k == "image" then c2 = c2 + 1
      elseif k == "url" then c3 = c3 + 1
      elseif k == "files" then c4 = c4 + 1 end
      if entry.pinned then c5 = c5 + 1 end
      if tab_matches(entry, filter) then
        if entry.pinned then pinned[#pinned + 1] = entry
        else rest[#rest + 1] = entry end
      end
    end
  end
  for _, entry in ipairs(rest) do pinned[#pinned + 1] = entry end
  local tc = string.format("%d,%d,%d,%d,%d,%d", c0, c1, c2, c3, c4, c5)
  return pinned, tc
end

local function filtered(history, query, filter)
  local list = filtered_and_counts(history, query, filter)
  return list
end

local function placeholder(query, filter)
  if query and query ~= "" and query ~= "/" then return "没有匹配的剪贴板内容" end
  if filter and filter ~= 0 then return "当前分类暂无记录" end
  if settings.paused then return "剪贴板记录已暂停" end
  return "剪贴板历史为空，复制任意文本、图片或文件即可记录"
end

local function list_command(history, query, filter)
  local list, tc = filtered_and_counts(history, query, filter)
  local items = {}
  if #list == 0 then
    items[1] = {
      text = placeholder(query, filter),
      comment = "",
      label = encode_fields({ kind = "placeholder", tc = tc }, false),
    }
  else
    local count = math.min(#list, MAX_EMIT)
    for i = 1, count do
      local entry = list[i]
      local shown = entry.preview
      if shown == "" then shown = preview(entry.text, settings.preview_chars) end
      local probe = entry.text ~= "" and entry.text or shown
      local secret = entry.secret or is_secret(probe)
      if secret and settings.secret_mode == "mask" then
        shown = mask_secret(shown)
      end
      local tag = secret and "敏感" or tag_of(entry)
      items[i] = {
        text = shown,
        comment = tag,
        label = cached_label_of(entry, i == 1 and tc or nil),
      }
    end
  end
  return { type = "show_candidates", items = items }
end

local function empty(state)
  return { state = state, workspace = {}, handled = false, commands = {} }
end

local function emit_list(state, history, filter)
  state.open = true
  local out = empty(state)
  out.handled = true
  out.commands = { list_command(history or load(), state.query or "",
                                state.filter or filter or 0) }
  return out
end

-- ---- commands -------------------------------------------------------------

local function resolve_target(history, state, fields)
  if fields.id and fields.id ~= "" then
    local idx = find_entry(history, fields.id)
    if idx then return history[idx] end
  end
  local index = tonumber(fields.index or "")
  if index and index >= 0 then
    local list = filtered(history, state.query, state.filter)
    return list[index + 1]
  end
  return nil
end

local function apply_command(state, fields)
  local op = fields.op
  if op == "set_paused" then
    settings.paused = fields.value == "1"
    return
  end
  local history = load()
  if op == "note" then
    local entry = resolve_target(history, state, fields)
    if entry then
      entry.note = fields.text or ""
      invalidate_entry(entry)
      save(history)
    end
  elseif op == "edit" then
    local entry = resolve_target(history, state, fields)
    if entry then
      local text = fields.text or ""
      entry.text = text
      entry.preview = (fields.preview and fields.preview ~= "") and fields.preview
                      or preview(text, settings.preview_chars)
      entry.text_file = fields.text_file or entry.text_file
      local probe = text ~= "" and text or entry.preview
      entry.sub = (fields.sub and fields.sub ~= "") and fields.sub or classify_text(probe)
      if entry.sub == "url" then
        local next_url = (probe:match("^%s*(.-)%s*$") or probe)
        if next_url ~= entry.url then entry.url_title = "" end
        entry.url = next_url
        entry.color = ""
      elseif entry.sub == "color" then
        entry.url = ""
        entry.url_title = ""
        entry.color = (fields.color and fields.color ~= "") and fields.color
                      or (probe:match("^%s*(.-)%s*$") or probe)
      else
        entry.url = ""
        entry.url_title = ""
        entry.color = ""
      end
      entry.secret = is_secret(probe)
      entry.bytes = n(fields, "bytes")
      local ts = now_ms()
      if ts > 0 then entry.time = ts end
      invalidate_entry(entry)
      save(history)
    end
  elseif op == "used" then
    local index = find_entry(history, fields.id or "")
    if index then
      local entry = table.remove(history, index)
      entry.use = (entry.use or 1) + 1
      local ts = now_ms()
      if ts > 0 then entry.time = math.max(entry.time or 0, ts) end
      invalidate_entry(entry)
      if settings.move_to_top then
        table.insert(history, 1, entry)
      else
        table.insert(history, math.min(index, #history + 1), entry)
      end
      save(history)
    end
  elseif op == "batch" then
    local ids = {}
    for id in (fields.ids or ""):gmatch("[^,]+") do ids[id] = true end
    local action = fields.action or "delete"
    local kept = {}
    for _, entry in ipairs(history) do
      if ids[entry.id] then
        if action == "pin" then
          entry.pinned = fields.value ~= "0"
          invalidate_entry(entry)
          kept[#kept + 1] = entry
        end
      else
        kept[#kept + 1] = entry
      end
    end
    save(kept)
  elseif op == "clear_unpinned" then
    local kept = {}
    for _, entry in ipairs(history) do
      if entry.pinned then kept[#kept + 1] = entry end
    end
    save(kept)
  elseif op == "set_title" then
    local index = find_entry(history, fields.id or "")
    if index then
      history[index].url_title = fields.title or ""
      invalidate_entry(history[index])
      save(history)
    end
  elseif op == "set_ocr" then
    local index = find_entry(history, fields.id or "")
    if index then
      history[index].ocr = fields.ocr or ""
      invalidate_entry(history[index])
      save(history)
    end
  elseif op == "import" then
    remember(fields)
  elseif op == "forget" then
    local index = find_entry(history, fields.id or "")
    if index then
      table.remove(history, index)
      save(history)
    end
  end
end

-- ---- plugin entry points --------------------------------------------------

function pime.init(config)
  cached_raw = nil
  cached_history = nil
  local s = config and config.settings
  if type(s) ~= "table" then return end
  if type(s.enabled) == "boolean" then settings.enabled = s.enabled end
  if type(s.paused) == "boolean" then settings.paused = s.paused end
  if type(s.max_items) == "number" and s.max_items >= 1 then
    settings.max_items = math.floor(s.max_items)
  end
  if type(s.retention_days) == "number" and s.retention_days >= 0 then
    settings.retention_days = math.floor(s.retention_days)
  end
  if type(s.preview_chars) == "number" and s.preview_chars >= 4 then
    settings.preview_chars = math.floor(s.preview_chars)
  end
  if type(s.inline_chars) == "number" and s.inline_chars >= 64 then
    settings.inline_chars = math.floor(s.inline_chars)
  end
  if type(s.max_image_mb) == "number" and s.max_image_mb >= 1 then
    settings.max_image_mb = math.floor(s.max_image_mb)
  end
  if type(s.capture_text) == "boolean" then settings.capture_text = s.capture_text end
  if type(s.capture_images) == "boolean" then settings.capture_images = s.capture_images end
  if type(s.ocr_images) == "boolean" then settings.ocr_images = s.ocr_images end
  if type(s.capture_files) == "boolean" then settings.capture_files = s.capture_files end
  if type(s.source_app) == "boolean" then settings.source_app = s.source_app end
  if type(s.move_to_top) == "boolean" then settings.move_to_top = s.move_to_top end
  if type(s.fetch_url_titles) == "boolean" then settings.fetch_url_titles = s.fetch_url_titles end
  if type(s.tabs_images) == "boolean" then settings.tabs_images = s.tabs_images end
  if type(s.tabs_links) == "boolean" then settings.tabs_links = s.tabs_links end
  if type(s.tabs_files) == "boolean" then settings.tabs_files = s.tabs_files end
  if type(s.tabs_pinned) == "boolean" then settings.tabs_pinned = s.tabs_pinned end
  if type(s.secret_mode) == "string" then settings.secret_mode = s.secret_mode end
  if type(s.click_behavior) == "string" then settings.click_behavior = s.click_behavior end
  if type(s.density) == "string" then settings.density = s.density end
  if type(s.hotkey) == "string" then settings.hotkey = s.hotkey end
  if type(s.double_copy) == "string" then settings.double_copy = s.double_copy end
  if type(s.excluded_apps) == "string" then settings.excluded_apps = s.excluded_apps end
end

function pime.process(input)
  local event = input.event
  if type(event) ~= "table" then return IDLE_REPLY end
  local state = input.state
  if event.type ~= "clipboard" and (type(state) ~= "table" or not state.open) then
    return IDLE_REPLY
  end
  if type(state) ~= "table" then state = {} end
  if state.filter == nil then state.filter = 0 end
  if state.query == nil then state.query = "" end

  if event.type == "clipboard" then
    local action = event.action
    if action == 0 then
      if not settings.enabled then return empty(state) end
      local fields = decode_fields(event.text)
      if fields.op == "add" or fields.id then
        if not settings.paused then remember(fields) end
      elseif type(event.text) == "string" and event.text ~= "" then
        if not settings.paused then
          remember({
            id = "legacy-" .. #event.text,
            kind = "text", sub = "plain", text = event.text,
            preview = preview(event.text, settings.preview_chars),
          })
        end
      end
      return empty(state)
    elseif action == 1 then
      state.query = ""
      state.filter = 0
      return emit_list(state, load(), 0)
    elseif action == 3 then
      state.query = event.text or ""
      return emit_list(state, load(), state.filter)
    elseif action == 6 then
      state.filter = event.filter or 0
      return emit_list(state, load(), state.filter)
    elseif action == 7 then
      local fields = decode_fields(event.text)
      apply_command(state, fields)
      if state.open then return emit_list(state, load(), state.filter) end
      return empty(state)
    elseif action == 4 or action == 5 then
      local history = load()
      local list = filtered(history, state.query, state.filter)
      local entry = list[(event.index or 0) + 1]
      if entry then
        if action == 4 then
          entry.pinned = not entry.pinned
          invalidate_entry(entry)
        else
          for i = #history, 1, -1 do
            if history[i] == entry then table.remove(history, i); break end
          end
        end
        save(history)
      end
      return emit_list(state, load(), state.filter)
    elseif action == 2 then
      state.open = false
      state.query = ""
      state.filter = 0
      local out = empty(state)
      out.handled = true
      out.commands = { { type = "hide_candidates" } }
      return out
    end
    return empty(state)
  end

  if not state.open then return empty(state) end

  if event.type == "candidate" then
    local history = load()
    local list = filtered(history, state.query, state.filter)
    local index = event.index
    local entry = type(index) == "number" and list[index + 1] or nil
    state.open = false
    state.query = ""
    state.filter = 0
    local out = empty(state)
    out.handled = true
    if entry and entry.kind ~= "placeholder" then
      if entry.kind == "text" and entry.text ~= "" then
        out.commands = { { type = "commit", text = entry.text } }
      else
        out.commands = { { type = "commit",
                           text = encode_fields(meta_fields(entry, nil), true) } }
      end
      local at = find_entry(history, entry.id)
      if at then
        local used = table.remove(history, at)
        used.use = (used.use or 1) + 1
        local ts = now_ms()
        if ts > 0 then used.time = math.max(used.time or 0, ts) end
        invalidate_entry(used)
        if settings.move_to_top then
          table.insert(history, 1, used)
        else
          table.insert(history, math.min(at, #history + 1), used)
        end
        save(history)
      end
    else
      out.commands = { { type = "hide_candidates" } }
    end
    return out
  end

  if event.type == "key" then
    local keycode = event.keycode
    if keycode == 27 then
      state.open = false
      state.query = ""
      state.filter = 0
      local out = empty(state)
      out.handled = true
      out.commands = { { type = "hide_candidates" } }
      return out
    end
    if keycode == 33 or keycode == 34 or keycode == 38 or keycode == 40 then
      local out = empty(state)
      out.handled = true
      out.commands = { list_command(load(), state.query, state.filter) }
      return out
    end
    state.open = false
    state.query = ""
    state.filter = 0
    return empty(state)
  end

  if event.type == "text" or event.type == "reset" then
    state.open = false
    state.query = ""
    state.filter = 0
  end
  return empty(state)
end

function pime.on_event(input)
  local state = input and input.state
  if type(state) ~= "table" or not state.open then return IDLE_REPLY end
  return empty(state)
end

function pime.shutdown()
  cached_raw = nil
  cached_history = nil
end
