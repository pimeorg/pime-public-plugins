-- pime-clipboard 2.4.0: smart clipboard history, rich multi-line cards,
-- code/math/timestamp/OTP classification, Content Hub (templates, quick
-- phrases, symbols, kaomoji), custom snippet creation, and full undo stack.

local settings = {
  enabled = true,
  paused = false,
  panel_layout = "split",
  hotkey = "ctrl_alt_v",
  max_items = 300,
  retention_days = 30,
  preview_chars = 160,
  inline_chars = 4096,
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
  tabs_code = true,
  tabs_images = true,
  tabs_links = true,
  tabs_files = true,
  tabs_pinned = true,
  tabs_hub = true,
  fetch_url_titles = true,
  double_copy = "none",
  excluded_apps = "",
}

local KEY = "history"
local CUSTOM_HUB_KEY = "custom_hub"
local MAX_EMIT = 220
local cached_raw = nil
local cached_history = nil
local cached_custom_hub = nil
local last_undo = nil
local create_seq = 0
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

-- ---- Built-in Content Hub (百宝箱: 动态模板 / 常用语 / 精选符号 / 颜文字) -----
-- hub_cat: 1 = 模板 (tpl), 2 = 常用语 (phrase), 3 = 符号 (sym), 4 = 颜文字 (kao)

local BUILTIN_HUB = {
  -- 1. 动态时间与效率模板 (hub_cat = 1)
  { id = "hub-tpl-date", cat = 1, sub = "template", text = "{{date}}",
    note = "今日标准日期 (YYYY-MM-DD)", alias = "rq riqi date 今天" },
  { id = "hub-tpl-datezh", cat = 1, sub = "template", text = "{{date_zh}} {{weekday}}",
    note = "今日中文日期与星期", alias = "rq zw xingqi 年月日" },
  { id = "hub-tpl-datetime", cat = 1, sub = "template", text = "{{datetime}}",
    note = "当前精确日期时间", alias = "sj shijian now 现在" },
  { id = "hub-tpl-iso", cat = 1, sub = "template", text = "{{iso}}",
    note = "ISO-8601 带时区时间戳", alias = "iso timestamp" },
  { id = "hub-tpl-unix", cat = 1, sub = "template", text = "{{unix}}",
    note = "当前 Unix 秒级时间戳", alias = "unix epoch ts" },
  { id = "hub-tpl-uuid", cat = 1, sub = "template", text = "{{uuid}}",
    note = "每次粘贴生成全新 UUID v4", alias = "uuid guid 随机标识" },
  { id = "hub-tpl-mdcode", cat = 1, sub = "template", text = "```\n{{clipboard}}\n```",
    note = "Markdown 代码块包裹当前剪贴板", alias = "md code 代码块" },
  { id = "hub-tpl-mddetails", cat = 1, sub = "template",
    text = "<details>\n<summary>点击展开详情</summary>\n\n{{clipboard}}\n\n</details>",
    note = "Markdown 折叠面板包裹剪贴板", alias = "md details 折叠" },
  { id = "hub-tpl-mdlink", cat = 1, sub = "template", text = "[链接说明]({{clipboard}})",
    note = "Markdown 超链接包裹当前剪贴板网址", alias = "md link 链接" },
  { id = "hub-tpl-mdtable", cat = 1, sub = "template",
    text = "| 项目 | 内容 | 说明 |\n| :--- | :--- | :--- |\n| 示例 1 | 数据 | 备注 |\n| 示例 2 | 数据 | 备注 |",
    note = "Markdown 标准三列表格骨架", alias = "md table 表格" },
  { id = "hub-tpl-meeting", cat = 1, sub = "template",
    text = "【会议纪要】{{date}}（{{weekday}}）\n• 会议主题：\n• 参会人员：\n• 核心结论：\n• 待办事项（TODO）：\n  1. ",
    note = "结构化会议纪要模板", alias = "hyjy huiyi 会议纪要" },
  { id = "hub-tpl-bug", cat = 1, sub = "template",
    text = "【问题排查反馈】{{datetime}}\n1. 复现步骤：\n2. 预期表现：\n3. 实际表现：\n4. 相关日志 / 现场：\n{{clipboard}}",
    note = "Bug 提单与排查反馈模板", alias = "bug fankui 问题反馈" },

  -- 2. 职场沟通与开发高频常用语 (hub_cat = 2)
  { id = "hub-phr-ack", cat = 2, sub = "phrase",
    text = "收到，我马上跟进处理，有进展第一时间同步。",
    note = "职场回复：收到跟进", alias = "sd shoudao 收到 回复" },
  { id = "hub-phr-lgtm", cat = 2, sub = "phrase",
    text = "已仔细核对确认无误，可以按计划推进，辛苦了！",
    note = "职场回复：核对通过", alias = "qr queren 确认 lgtm" },
  { id = "hub-phr-busy", cat = 2, sub = "phrase",
    text = "消息已收到，目前正在处理紧急事务，稍后详细回复您。",
    note = "职场回复：忙碌稍后", alias = "sh shaohou 稍后" },
  { id = "hub-phr-mail", cat = 2, sub = "phrase",
    text = "感谢您的耐心审阅与支持，如有任何问题欢迎随时沟通！\n\n此致\n敬礼",
    note = "商务邮件礼貌落款", alias = "yj youjian 邮件 敬礼" },
  { id = "hub-phr-file", cat = 2, sub = "phrase",
    text = "相关资料与附件已整理发送，请查收；如有任何格式或打开问题请随时告知。",
    note = "附件发送提醒", alias = "fj fujian 附件 查收" },
  { id = "hub-phr-todo", cat = 2, sub = "phrase",
    text = "- [ ] 待办事项 1\n- [ ] 待办事项 2\n- [x] 已完成事项",
    note = "Markdown 任务勾选清单", alias = "todo checklist 待办" },
  { id = "hub-phr-feat", cat = 2, sub = "code", lang = "Git",
    text = "feat: ",
    note = "Git 提交前缀：新功能", alias = "git commit feat" },
  { id = "hub-phr-fix", cat = 2, sub = "code", lang = "Git",
    text = "fix: ",
    note = "Git 提交前缀：缺陷修复", alias = "git commit fix" },
  { id = "hub-phr-refactor", cat = 2, sub = "code", lang = "Git",
    text = "refactor: ",
    note = "Git 提交前缀：代码重构", alias = "git commit refactor" },
  { id = "hub-phr-pwsh-utf8", cat = 2, sub = "code", lang = "PowerShell",
    text = "[Console]::OutputEncoding = [System.Text.Encoding]::UTF8; $OutputEncoding = [System.Text.Encoding]::UTF8; chcp 65001 >$null",
    note = "PowerShell 终端 UTF-8 防乱码配置", alias = "utf8 powershell 编码 乱码" },
  { id = "hub-phr-pwsh-proxy", cat = 2, sub = "code", lang = "PowerShell",
    text = "$env:HTTP_PROXY=\"http://127.0.0.1:7897\"; $env:HTTPS_PROXY=\"http://127.0.0.1:7897\"; $env:ALL_PROXY=\"socks5://127.0.0.1:7897\"",
    note = "PowerShell 终端临时代理环境变量", alias = "proxy daili 代理 7897" },
  { id = "hub-phr-cmd-proxy", cat = 2, sub = "code", lang = "Shell",
    text = "set HTTP_PROXY=http://127.0.0.1:7897&& set HTTPS_PROXY=http://127.0.0.1:7897",
    note = "CMD 终端临时代理环境变量", alias = "proxy daili cmd 代理" },
  { id = "hub-phr-port", cat = 2, sub = "code", lang = "PowerShell",
    text = "Get-NetTCPConnection -State Listen | Sort-Object LocalPort | Select-Object LocalAddress,LocalPort,OwningProcess,@{N='Process';E={(Get-Process -Id $_.OwningProcess -EA 0).ProcessName}} -First 25",
    note = "Windows 监听端口与所属进程速查", alias = "port duankou 端口 进程" },
  { id = "hub-phr-pymain", cat = 2, sub = "code", lang = "Python",
    text = "#!/usr/bin/env python3\n# -*- coding: utf-8 -*-\nfrom __future__ import annotations\n\n\ndef main() -> None:\n    pass\n\n\nif __name__ == \"__main__\":\n    main()",
    note = "Python 标准脚本骨架", alias = "py python main 模板" },

  -- 3. 精选高频排版符号 (hub_cat = 3)
  { id = "hub-sym-rarrow", cat = 3, sub = "symbol", text = "→",
    note = "右箭头", alias = "yjt jiantou arrow 指引 推导" },
  { id = "hub-sym-larrow", cat = 3, sub = "symbol", text = "←",
    note = "左箭头", alias = "zjt jiantou arrow" },
  { id = "hub-sym-biarrow", cat = 3, sub = "symbol", text = "↔",
    note = "双向箭头", alias = "sxjt jiantou arrow 互转" },
  { id = "hub-sym-darrow", cat = 3, sub = "symbol", text = "⇒",
    note = "双线右推导箭头", alias = "tdjt jiantou 蕴含 导出" },
  { id = "hub-sym-check", cat = 3, sub = "symbol", text = "✓",
    note = "对勾 / 已完成", alias = "dg duigou gouxuan check" },
  { id = "hub-sym-cross", cat = 3, sub = "symbol", text = "✕",
    note = "叉号 / 否定", alias = "ch chahao cross" },
  { id = "hub-sym-star", cat = 3, sub = "symbol", text = "★",
    note = "实心五角星", alias = "wjx star 重点 星标" },
  { id = "hub-sym-bullet", cat = 3, sub = "symbol", text = "•",
    note = "项目圆点", alias = "yd yuandian bullet 列表" },
  { id = "hub-sym-cquote1", cat = 3, sub = "symbol", text = "「」",
    note = "直角单引号", alias = "zjyh yinhao kuohao 排版" },
  { id = "hub-sym-cquote2", cat = 3, sub = "symbol", text = "『』",
    note = "直角双引号", alias = "szjyh yinhao kuohao 排版" },
  { id = "hub-sym-lenticular", cat = 3, sub = "symbol", text = "【】",
    note = "方头黑括号", alias = "ftkh kuohao 标题 强调" },
  { id = "hub-sym-pm", cat = 3, sub = "symbol", text = "±",
    note = "正负号", alias = "zfh shuxue 误差" },
  { id = "hub-sym-mul", cat = 3, sub = "symbol", text = "×",
    note = "标准乘号 / 分辨率连接符", alias = "chenghao shuxue 尺寸" },
  { id = "hub-sym-div", cat = 3, sub = "symbol", text = "÷",
    note = "标准除号", alias = "chuhao shuxue" },
  { id = "hub-sym-approx", cat = 3, sub = "symbol", text = "≈",
    note = "约等于", alias = "ydy shuxue 大约" },
  { id = "hub-sym-neq", cat = 3, sub = "symbol", text = "≠",
    note = "不等于", alias = "bdy shuxue" },
  { id = "hub-sym-leqgeq", cat = 3, sub = "symbol", text = "≤ ≥",
    note = "小于等于 / 大于等于", alias = "xydy dydy shuxue" },
  { id = "hub-sym-deg", cat = 3, sub = "symbol", text = "℃",
    note = "摄氏度", alias = "ssd wendu 温度 单位" },
  { id = "hub-sym-circled", cat = 3, sub = "symbol",
    text = "① ② ③ ④ ⑤ ⑥ ⑦ ⑧ ⑨ ⑩",
    note = "带圈数字序号 1-10", alias = "dqsz xuhao 序号" },
  { id = "hub-sym-arrows", cat = 3, sub = "symbol",
    text = "→ ← ↑ ↓ ↔ ⇒ ⇐ ⇔ ↗ ↘ ➜ ➤ ▸ ▾",
    note = "常用箭头符号集", alias = "jtdq jiantou 箭头合集" },
  { id = "hub-sym-greek", cat = 3, sub = "symbol",
    text = "α β γ δ ε θ λ μ π σ φ ω Δ Σ Ω",
    note = "常用希腊字母集", alias = "xlzm greek 数学物理" },
  { id = "hub-sym-math", cat = 3, sub = "symbol",
    text = "∞ ∑ ∏ √ ∫ ∂ ∇ ∈ ∉ ⊂ ⊃ ∪ ∩ ∀ ∃",
    note = "高等数学与集合符号集", alias = "sxfh math 微积分" },

  -- 4. 精选情绪标签颜文字 (hub_cat = 4)
  { id = "hub-kao-cheer", cat = 4, sub = "kaomoji", text = "٩(๑❛ᴗ❛๑)۶",
    note = "开心欢呼", alias = "kx kaixin huanhu 颜文字" },
  { id = "hub-kao-smile", cat = 4, sub = "kaomoji", text = "(*^▽^*)",
    note = "灿烂微笑", alias = "wx weixiao kaixin 颜文字" },
  { id = "hub-kao-yay", cat = 4, sub = "kaomoji", text = "(ﾉ>ω<)ﾉ",
    note = "兴奋撒花", alias = "xf xingfen sahua 颜文字" },
  { id = "hub-kao-fight", cat = 4, sub = "kaomoji", text = "✧*｡٩(ˊᗜˋ*)و✧*｡",
    note = "元气加油 / 冲鸭", alias = "jy jiayou qingzhu 颜文字" },
  { id = "hub-kao-cute", cat = 4, sub = "kaomoji", text = "(｡・ω・｡)",
    note = "乖巧卖萌", alias = "gq mm keai 可爱 颜文字" },
  { id = "hub-kao-sweet", cat = 4, sub = "kaomoji", text = "(๑╹◡╹๑)",
    note = "软萌乖巧", alias = "keai 软萌 颜文字" },
  { id = "hub-kao-bear", cat = 4, sub = "kaomoji", text = "ʕ•ᴥ•ʔ",
    note = "呆萌小熊", alias = "xx xiaoxiong bear 颜文字" },
  { id = "hub-kao-cat", cat = 4, sub = "kaomoji", text = "(=^･ω･^=)",
    note = "可爱猫咪", alias = "mm maomi cat 喵 颜文字" },
  { id = "hub-kao-love", cat = 4, sub = "kaomoji", text = "(´,,•ω•,,)♡",
    note = "喜欢比心", alias = "xh bixin aixin 爱心 颜文字" },
  { id = "hub-kao-shrug1", cat = 4, sub = "kaomoji", text = "╮(╯▽╰)╭",
    note = "无奈摊手", alias = "wn wunai tanshou 颜文字" },
  { id = "hub-kao-shrug2", cat = 4, sub = "kaomoji", text = "¯\\_(ツ)_/¯",
    note = "经典耸肩摊手", alias = "sj tanshou shrug 颜文字" },
  { id = "hub-kao-tired", cat = 4, sub = "kaomoji", text = "(´-ω-｀)",
    note = "疲惫困倦", alias = "kun pibei 叹气 颜文字" },
  { id = "hub-kao-huh", cat = 4, sub = "kaomoji", text = "(⊙_⊙)?",
    note = "疑惑发懵", alias = "yh yihuo wenhao 颜文字" },
  { id = "hub-kao-cry", cat = 4, sub = "kaomoji", text = "(╥﹏╥)",
    note = "委屈大哭", alias = "wq weiqu daku ku 颜文字" },
  { id = "hub-kao-tears", cat = 4, sub = "kaomoji", text = "ಥ_ಥ",
    note = "感动流泪", alias = "gd liulei ku 颜文字" },
  { id = "hub-kao-bow", cat = 4, sub = "kaomoji", text = "m(_ _)m",
    note = "诚恳鞠躬感谢 / 拜托", alias = "jg jugong baituo ganxie 颜文字" },
  { id = "hub-kao-hug", cat = 4, sub = "kaomoji", text = "(づ￣ 3￣)づ",
    note = "热情抱抱", alias = "bb baobao 颜文字" },
  { id = "hub-kao-shock", cat = 4, sub = "kaomoji", text = "Σ( ° △ °)",
    note = "震惊吃惊", alias = "zj zhenjing chijing 颜文字" },
  { id = "hub-kao-flip", cat = 4, sub = "kaomoji", text = "(╯°□°）╯︵ ┻━┻",
    note = "抓狂掀桌", alias = "xz xianzhuo shengqi 颜文字" },
  { id = "hub-kao-stare", cat = 4, sub = "kaomoji", text = "ಠ_ಠ",
    note = "无语凝视", alias = "wy wuyu ningshi 颜文字" },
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
  "op", "id", "kind", "sub", "lang", "otp", "hcat", "text", "preview",
  "text_file", "html_file", "rtf_file", "files_file", "image_file",
  "thumb_file", "color", "app", "app_path", "note", "url", "url_title",
  "ocr", "img_w", "img_h", "fc", "time", "bytes", "use", "pinned",
  "missing", "ids", "action", "title", "tc", "hc", "undo",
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

-- ---- UTF-8 character-accurate multi-line preview --------------------------

local function truncate_utf8_bytes(text, byte_limit)
  if type(text) ~= "string" or #text <= byte_limit then return text or "" end
  local cut = byte_limit
  while cut > 0 do
    local byte = text:byte(cut + 1)
    if not byte or byte < 0x80 or byte >= 0xC0 then break end
    cut = cut - 1
  end
  return text:sub(1, cut)
end

local function truncate_utf8_chars(text, max_chars)
  if type(text) ~= "string" or text == "" then return "", false end
  local i = 1
  local len = #text
  local count = 0
  while i <= len do
    if count >= max_chars then
      return text:sub(1, i - 1), true
    end
    local b = text:byte(i)
    if b < 0x80 then
      i = i + 1
    elseif b < 0xE0 then
      i = i + 2
    elseif b < 0xF0 then
      i = i + 3
    else
      i = i + 4
    end
    count = count + 1
  end
  return text, false
end

local function basename_of(path)
  if type(path) ~= "string" or path == "" then return "" end
  local clean = path:gsub("[\\/]+$", "")
  return clean:match("([^\\/]+)$") or clean
end

local function dirname_of(path)
  if type(path) ~= "string" or path == "" then return "" end
  local clean = path:gsub("[\\/]+$", "")
  return clean:match("^(.*)[\\/][^\\/]+$") or ""
end

local function format_files_preview(text, file_count)
  if type(text) ~= "string" or text == "" then return "文件" end
  local names = {}
  local first_dir = ""
  for line in text:gmatch("[^\r\n]+") do
    local trimmed = line:match("^%s*(.-)%s*$") or ""
    if trimmed ~= "" then
      if #names == 0 then first_dir = dirname_of(trimmed) end
      names[#names + 1] = basename_of(trimmed)
    end
  end
  local total = math.max(#names, file_count or 0)
  if #names == 0 then return text end
  local head = names[1]
  if #names >= 2 then head = head .. "、" .. names[2] end
  if total > 2 then
    head = head .. string.format(" 等 %d 项", total)
  end
  if first_dir ~= "" then
    return head .. "\n" .. first_dir
  end
  return head
end

-- Preserves up to 4 clean lines and leading indentation (tabs -> 2 spaces) so
-- code snippets, lists, and paragraphs look natural instead of flat mash.
local function rich_preview(text, char_limit, keep_multiline)
  if type(text) ~= "string" then return "" end
  local norm = text:gsub("\r\n", "\n"):gsub("\r", "\n")
  if keep_multiline == false then
    local flat = norm:gsub("%s+", " "):gsub("^%s+", ""):gsub("%s+$", "")
    if flat == "" then return "（空白）" end
    local head, cut = truncate_utf8_chars(flat, char_limit)
    return cut and (head .. "…") or head
  end
  local lines = {}
  local more_lines = false
  for raw_line in (norm .. "\n"):gmatch("(.-)\n") do
    local cleaned = raw_line:gsub("\t", "  "):gsub("%s+$", "")
    if cleaned:match("%S") then
      if #lines < 4 then
        -- Trim excessive leading indent (> 8 spaces) while keeping code structure
        local lead, rest = cleaned:match("^( *)(.*)$")
        if lead and #lead > 8 then
          cleaned = string.rep(" ", 6) .. rest
        end
        lines[#lines + 1] = cleaned
      else
        more_lines = true
        break
      end
    end
  end
  if #lines == 0 then return "（空白）" end
  local joined = table.concat(lines, "\n")
  local head, cut = truncate_utf8_chars(joined, char_limit)
  if cut or more_lines then
    head = head:gsub("%s+$", "") .. "…"
  end
  return head
end

-- ---- intelligent semantic classification ----------------------------------

local function looks_like_path(line)
  return line:match("^[A-Za-z]:[\\/]") ~= nil or line:match("^\\\\[%w_%-%.]+[\\/]") ~= nil
end

local function is_latex_or_cjk_prose(sample)
  if sample:find("\\frac{", 1, true) or sample:find("\\sqrt{", 1, true) or
     sample:find("\\begin{", 1, true) or sample:find("\\end{", 1, true) or
     sample:find("\\sum", 1, true) or sample:find("\\int", 1, true) or
     sample:find("\\partial", 1, true) or sample:find("$$", 1, true) then
    return true
  end
  local cjk_chars = 0
  local ascii_nonspace = 0
  local i = 1
  local len = math.min(#sample, 1200)
  while i <= len do
    local b = sample:byte(i)
    if b < 0x80 then
      if b > 32 then ascii_nonspace = ascii_nonspace + 1 end
      i = i + 1
    elseif b >= 0xE0 and b < 0xF0 then
      cjk_chars = cjk_chars + 1
      i = i + 3
    elseif b >= 0xC0 and b < 0xE0 then
      i = i + 2
    else
      i = i + 4
    end
  end
  return cjk_chars >= 12 and cjk_chars * 2 > ascii_nonspace
end

local function detect_code_language(text, trimmed)
  if (trimmed:sub(1, 1) == "{" and trimmed:sub(-1) == "}") or
     (trimmed:sub(1, 1) == "[" and trimmed:sub(-1) == "]") then
    if trimmed:find("\"%s*:") or trimmed:find(":%s*\"") or
       trimmed:find(":%s*%d") or trimmed:find(":%s*true") or
       trimmed:find(":%s*false") or trimmed:find(":%s*%[") then
      return "JSON"
    end
  end
  local head = trimmed:sub(1, 800)
  local lower = string.lower(head)
  if lower:match("^<!doctype%s+html") or lower:match("^<html") or
     lower:match("^<%?xml%s+") or
     (head:find("</div", 1, true) or head:find("</span", 1, true) or
      head:find("</script", 1, true)) then
    return "HTML"
  end
  if head:find("#include", 1, true) or head:find("std::", 1, true) or
     head:find("nullptr", 1, true) or head:find("constexpr ", 1, true) or
     head:find("reinterpret_cast<", 1, true) or head:find("static_cast<", 1, true) or
     head:match("int%s+main%s*%(") then
    return "C++"
  end
  if head:find("fn main(", 1, true) or head:find("pub fn ", 1, true) or
     head:find("impl ", 1, true) or head:find("let mut ", 1, true) or
     head:find("#[derive(", 1, true) then
    return "Rust"
  end
  if (head:find("package ", 1, true) and head:find("func ", 1, true)) or
     (head:find(" := ", 1, true) and head:find("func ", 1, true)) or
     head:find("fmt.Print", 1, true) then
    return "Go"
  end
  if (head:find("def ", 1, true) and head:find("):", 1, true)) or
     (head:match("def%s+[%w_]+%s*%(") and head:find(":", 1, true)) or
     (head:find("import ", 1, true) and head:find("from ", 1, true)) or
     head:find("if __name__ ==", 1, true) then
    return "Python"
  end
  if head:find("interface ", 1, true) or head:find("export const ", 1, true) or
     head:find("export default ", 1, true) or
     head:find("export function ", 1, true) or head:find("console.log(", 1, true) or
     head:find(" => ", 1, true) or head:find("async function ", 1, true) then
    return "JS/TS"
  end
  if head:find("local function ", 1, true) or
     (head:find("local ", 1, true) and (head:find("elseif ", 1, true) or head:find("ipairs(", 1, true))) then
    return "Lua"
  end
  if lower:match("^%s*select%s+.+%s+from%s+") or
     lower:match("^%s*insert%s+into%s+") or
     lower:match("^%s*update%s+[%w_]+%s+set%s+") or
     lower:match("^%s*create%s+table%s+") then
    return "SQL"
  end
  if head:find("$env:", 1, true) or head:find("Get-", 1, true) or
     head:find("Select-Object", 1, true) or head:find("Where-Object", 1, true) then
    return "PowerShell"
  end
  if head:match("^#!/bin/") or head:match("^#!/usr/bin/env%s+") or
     head:match("^%s*curl%s+%-") or
     head:match("^%s*docker%s+") or head:match("^%s*git%s+[a-z]+%s+") or
     head:match("^%s*cmake%s+%-") then
    return "Shell"
  end

  -- Generic multi-line code fallback: reject LaTeX math and CJK-heavy prose/notes,
  -- and require >= 2 genuine code-structured lines so prose with `{` or `;` never leaks in.
  if text:find("\n", 1, true) and not is_latex_or_cjk_prose(head) then
    local total_lines = 0
    local code_lines = 0
    for raw_line in head:gmatch("[^\r\n]+") do
      local l = raw_line:match("^%s*(.-)%s*$") or ""
      if l ~= "" then
        total_lines = total_lines + 1
        local last = l:sub(-1)
        if (last == ";" or last == "{" or last == "}") and not l:find("^\\") then
          code_lines = code_lines + 1
        elseif l:match("^//") or l:match("^/%*") or l:match("^#define%s+") or
               l:match("^return%s+") or l:match("^const%s+[%w_]+") or
               l:match("^let%s+[%w_]+") or l:match("^var%s+[%w_]+") or
               l:match("^function%s*[%w_]*%(") or l:match("^if%s*%(") or
               l:match("^for%s*%(") or l:match("^while%s*%(") or
               l:find(" == ", 1, true) or l:find(" != ", 1, true) or
               l:find(" -> ", 1, true) then
          code_lines = code_lines + 1
        end
        if total_lines >= 24 then break end
      end
    end
    if code_lines >= 2 and code_lines * 3 >= math.min(total_lines, 12) then
      return "Code"
    end
  end
  return nil
end

local OTP_KEYWORDS = {
  "验证码", "校验码", "动态码", "确认码", "安全码", "提取码", "取件码",
  "verification code", "security code", "auth code", "otp", "passcode",
}

local function detect_otp(text)
  if type(text) ~= "string" or #text > 600 then return nil end
  local lower = string.lower(text)
  local has_kw = false
  for i = 1, #OTP_KEYWORDS do
    if lower:find(OTP_KEYWORDS[i], 1, true) then
      has_kw = true
      break
    end
  end
  if not has_kw then return nil end
  for digits in text:gmatch("%d+") do
    if #digits >= 4 and #digits <= 8 then
      -- Skip obvious years like 2024..2029 when followed by date separators
      if not (#digits == 4 and tonumber(digits) >= 2020 and tonumber(digits) <= 2035 and
              text:find(digits .. "[%-/年]")) then
        return digits
      end
    end
  end
  return nil
end

local function is_unix_timestamp(trimmed)
  if trimmed:match("^%d%d%d%d%d%d%d%d%d%d$") then
    local v = tonumber(trimmed)
    return v and v >= 946684800 and v <= 4102444800
  elseif trimmed:match("^%d%d%d%d%d%d%d%d%d%d%d%d%d$") then
    local v = tonumber(trimmed)
    return v and v >= 946684800000 and v <= 4102444800000
  end
  return false
end

local function is_math_expression(trimmed)
  if #trimmed < 3 or #trimmed > 120 or trimmed:find("\n") then return false end
  local expr = trimmed:gsub("=%s*$", "")
  if not expr:find("[%+%-%*/%%^]") then return false end
  if not expr:find("%d") then return false end
  -- Only digits, hex prefix, math operators, parens, spaces, decimal points
  if expr:find("[^%d%.%+%-%*/%%^%(%)%sA-Fa-fxX]") then return false end
  -- Exclude pure dates like 2026-12-30 or IP/ranges
  if expr:match("^%d%d%d%d%-%d%d?%-%d%d?$") then return false end
  if expr:match("^%d+%.%d+%.%d+%.%d+") then return false end
  if expr:match("^0[xX][%da-fA-F]+$") then return false end
  return true
end

local function classify_text(text)
  if type(text) ~= "string" or text == "" then return "plain", nil, nil end
  local trimmed = text:match("^%s*(.-)%s*$") or text
  if trimmed == "" then return "plain", nil, nil end

  if not trimmed:find("%s") then
    if trimmed:match("^https?://") or trimmed:match("^www%.[%w%-]+%.") then
      return "url", nil, nil
    end
    if trimmed:match("^[%w%._%+%-]+@[%w%.%-]+%.[A-Za-z][A-Za-z]+$") then
      return "email", nil, nil
    end
    if trimmed:match("^%d+%.%d+%.%d+%.%d+:%d+$") or
       trimmed:match("^localhost:%d+$") then
      return "ip", nil, nil
    end
  end

  local lower_trim = string.lower(trimmed)
  if trimmed:match("^#%x%x%x$") or trimmed:match("^#%x%x%x%x$") or
     trimmed:match("^#%x%x%x%x%x%x$") or trimmed:match("^#%x%x%x%x%x%x%x%x$") or
     lower_trim:match("^rgba?%(%s*%d+%s*,%s*%d+%s*,%s*%d+") or
     lower_trim:match("^hsla?%(%s*%d+") then
    return "color", nil, nil
  end

  if is_unix_timestamp(trimmed) then
    return "timestamp", nil, nil
  end

  if is_math_expression(trimmed) then
    return "math", nil, nil
  end

  local lines, paths = 0, 0
  for line in text:gmatch("[^\r\n]+") do
    local l = line:match("^%s*(.-)%s*$") or ""
    if l ~= "" then
      lines = lines + 1
      if looks_like_path(l) then paths = paths + 1 end
    end
  end
  if lines > 0 and paths == lines then return "path", nil, nil end

  local otp = detect_otp(trimmed)
  if otp then
    return "otp", nil, otp
  end

  local lang = detect_code_language(text, trimmed)
  if lang then
    return "code", lang, nil
  end

  return "plain", nil, nil
end

local function tag_of(entry)
  if entry.kind == "hub" then
    if entry.sub == "template" then return "模板" end
    if entry.sub == "symbol" then return "符号" end
    if entry.sub == "kaomoji" then return "颜文字" end
    if entry.sub == "code" then
      return (entry.lang and entry.lang ~= "") and ("代码·" .. entry.lang) or "代码"
    end
    return "常用语"
  end
  if entry.sub == "template" then return "模板" end
  if entry.sub == "url" then return "网址" end
  if entry.sub == "email" then return "邮箱" end
  if entry.sub == "color" then return "颜色" end
  if entry.sub == "path" then return "路径" end
  if entry.sub == "math" then return "算式" end
  if entry.sub == "timestamp" then return "时间戳" end
  if entry.sub == "ip" then return "端点" end
  if entry.sub == "otp" then
    return (entry.otp and entry.otp ~= "") and ("验证码 " .. entry.otp) or "验证码"
  end
  if entry.kind == "files" then return "文件" end
  if entry.kind == "image" then
    if entry.ocr and entry.ocr ~= "" then return "图片·文" end
    return "图片"
  end
  if entry.sub == "code" then
    if entry.lang and entry.lang ~= "" and entry.lang ~= "Code" then
      return "代码·" .. entry.lang
    end
    return "代码"
  end
  if entry.kind == "rich" then return "富文本" end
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
      return value:sub(1, 4) .. "••••••••" .. value:sub(-3)
    end
    return value
  end))
end

-- ---- entry construction & serialization -----------------------------------

local function entry_from_fields(fields)
  return {
    id = fields.id or "",
    kind = fields.kind or "text",
    sub = fields.sub or "plain",
    lang = fields.lang or "",
    otp = fields.otp or "",
    hcat = n(fields, "hcat"),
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

local function meta_fields(entry, tc, hc, undo_count)
  local ocr_short = (entry.ocr and entry.ocr ~= "") and truncate_utf8_bytes(entry.ocr, 800) or ""
  -- Include inline `text` whenever no external `text_file` exists and `text`
  -- differs from `preview` (e.g. multi-line items, Content Hub templates, user snippets).
  local inline_body = nil
  if (not entry.text_file or entry.text_file == "") and
     entry.text and entry.text ~= "" and entry.text ~= entry.preview then
    inline_body = truncate_utf8_bytes(entry.text, 8192)
  end
  return {
    id = entry.id,
    kind = entry.kind,
    sub = entry.sub,
    lang = (entry.lang and entry.lang ~= "") and entry.lang or nil,
    otp = (entry.otp and entry.otp ~= "") and entry.otp or nil,
    hcat = (entry.hcat and entry.hcat > 0) and entry.hcat or nil,
    text = inline_body,
    preview = entry.preview,
    text_file = entry.text_file,
    html_file = entry.html_file,
    rtf_file = entry.rtf_file,
    files_file = entry.files_file,
    image_file = entry.image_file,
    thumb_file = entry.thumb_file,
    color = entry.color,
    app = settings.source_app and entry.app or "",
    app_path = (settings.source_app and entry.app_path and entry.app_path ~= "") and entry.app_path or nil,
    fc = entry.file_count and entry.file_count > 0 and entry.file_count or nil,
    time = entry.time and entry.time > 0 and entry.time or nil,
    bytes = entry.bytes and entry.bytes > 0 and entry.bytes or nil,
    use = entry.use or 1,
    pinned = entry.pinned and "1" or "",
    note = entry.note,
    url = entry.url,
    url_title = entry.url_title,
    ocr = ocr_short,
    img_w = entry.img_w and entry.img_w > 0 and entry.img_w or nil,
    img_h = entry.img_h and entry.img_h > 0 and entry.img_h or nil,
    tc = tc,
    hc = (hc and hc > 0) and hc or nil,
    undo = (undo_count and undo_count > 0) and undo_count or nil,
  }
end

local function cached_label_of(entry, tc, hc, undo_count)
  if (tc and tc ~= "") or (hc and hc > 0) or (undo_count and undo_count > 0) then
    return encode_fields(meta_fields(entry, tc, hc, undo_count), false)
  end
  if settings.source_app then
    if not entry._label_on then
      entry._label_on = encode_fields(meta_fields(entry, nil, nil, nil), false)
    end
    return entry._label_on
  else
    if not entry._label_off then
      entry._label_off = encode_fields(meta_fields(entry, nil, nil, nil), false)
    end
    return entry._label_off
  end
end

-- ---- store with coherent in-memory cache ----------------------------------

local function normalize_loaded_entry(item, idx)
  if type(item) == "string" then
    return {
      id = "legacy-" .. idx, kind = "text", sub = "plain", lang = "", otp = "",
      hcat = 0, text = item, preview = rich_preview(item, settings.preview_chars, true),
      time = 0, use = 1, pinned = false,
      text_file = "", html_file = "", rtf_file = "", files_file = "",
      image_file = "", thumb_file = "", color = "", app = "", app_path = "",
      note = "", url = "", url_title = "", ocr = "",
      img_w = 0, img_h = 0, file_count = 0, bytes = #item,
    }
  elseif type(item) == "table" and type(item.text) == "string" then
    local entry = item
    entry.kind = entry.kind or "text"
    entry.sub = entry.sub or "plain"
    entry.lang = entry.lang or ""
    entry.otp = entry.otp or ""
    entry.hcat = entry.hcat or 0
    if (entry.kind == "text" or entry.kind == "rich") and
       (entry.sub == "plain" or entry.sub == "html" or entry.sub == "rtf" or
        (entry.sub == "code" and (entry.lang == "" or entry.lang == "Code"))) then
      local probe = entry.text ~= "" and entry.text or (entry.preview or "")
      local sub, lang, otp = classify_text(probe)
      if sub ~= "plain" then
        entry.sub = sub
        entry.lang = lang or ""
        if otp and entry.otp == "" then entry.otp = otp end
      elseif entry.sub == "code" then
        -- Auto-heal historical prose/math items previously misclassified as generic "Code"
        entry.sub = "plain"
        entry.lang = ""
      end
    end
    if entry.kind == "files" and entry.text ~= "" then
      entry.preview = format_files_preview(entry.text, entry.file_count)
    elseif not entry.preview or entry.preview == "" or
           (entry.text ~= "" and entry.text:find("\n") and not entry.preview:find("\n")) then
      entry.preview = rich_preview(entry.text, settings.preview_chars, true)
    end
    entry.id = entry.id or ("legacy-" .. idx)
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
    return entry
  end
  return nil
end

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
    local entry = normalize_loaded_entry(item, #history)
    if entry then history[#history + 1] = entry end
  end
  cached_raw = raw
  cached_history = history
  return history
end

local function entry_json(entry)
  if not entry._json then
    entry._json = pime.json.encode({
      id = entry.id, kind = entry.kind, sub = entry.sub,
      lang = entry.lang ~= "" and entry.lang or nil,
      otp = entry.otp ~= "" and entry.otp or nil,
      hcat = (entry.hcat and entry.hcat > 0) and entry.hcat or nil,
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

local hub_entries_cache = nil

local function build_hub_entries()
  if hub_entries_cache then return hub_entries_cache end
  local list = {}
  for i = 1, #BUILTIN_HUB do
    local src = BUILTIN_HUB[i]
    list[#list + 1] = {
      id = src.id,
      kind = "hub",
      sub = src.sub or "phrase",
      lang = src.lang or "",
      otp = "",
      hcat = src.cat or 2,
      text = src.text,
      preview = rich_preview(src.text, settings.preview_chars, true),
      text_file = "", html_file = "", rtf_file = "", files_file = "",
      image_file = "", thumb_file = "", color = "",
      app = "百宝箱", app_path = "",
      note = src.note or "",
      alias = src.alias or "",
      url = "", url_title = "", ocr = "",
      img_w = 0, img_h = 0, file_count = 0,
      time = 0, bytes = #src.text, use = 1, pinned = false,
    }
  end
  hub_entries_cache = list
  return list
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
  local tag = tag_of(entry)
  local full = table.concat({
    entry.text or "", entry.preview or "", entry.note or "",
    entry.alias or "", entry.app or "", entry.url or "",
    entry.url_title or "", entry.ocr or "", entry.lang or "", tag or "",
  }, "\n")
  entry._search = string.lower(full)
  local compact = table.concat({
    entry.preview or "", entry.note or "", entry.alias or "",
    entry.app or "", entry.url_title or "", entry.ocr or "", tag or "",
    truncate_utf8_bytes(entry.text or "", 768),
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

-- ---- history mutation & undo stack ----------------------------------------

local function now_ms()
  local time_api = pime.time
  if not time_api or not time_api.wall_ms then return 0 end
  local ok, value = pcall(time_api.wall_ms)
  if ok and type(value) == "number" then return math.floor(value) end
  return 0
end

local function clone_history_snapshot(history)
  local snap = {}
  for i = 1, #history do
    snap[i] = history[i]
  end
  return snap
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
    if entry.sub == "plain" or entry.sub == "html" or entry.sub == "rtf" or
       entry.sub == "code" or entry.sub == "" then
      local sub, lang, otp = classify_text(probe)
      if sub ~= "plain" then
        entry.sub = sub
        if lang and entry.lang == "" then entry.lang = lang end
        if otp and entry.otp == "" then entry.otp = otp end
      elseif entry.sub == "" then
        entry.sub = "plain"
      end
    end
    if entry.sub == "url" and entry.url == "" then
      entry.url = (probe:match("^%s*(.-)%s*$") or probe)
    end
    if entry.sub == "color" and entry.color == "" then
      entry.color = (probe:match("^%s*(.-)%s*$") or probe)
    end
  end

  if entry.kind == "files" then
    local src = entry.text ~= "" and entry.text or entry.preview
    entry.preview = format_files_preview(src, entry.file_count)
  elseif entry.text ~= "" then
    -- Always upgrade host single-line collapsed preview to rich multi-line preview
    entry.preview = rich_preview(entry.text, settings.preview_chars, true)
  elseif entry.preview == "" then
    entry.preview = "（空白）"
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

local function find_hub_entry(id)
  if not id or id == "" then return nil end
  local hub = build_hub_entries()
  for i = 1, #hub do
    if hub[i].id == id then return hub[i] end
  end
  return nil
end

-- ---- 8-Tab filtering & Content Hub ----------------------------------------
-- Tabs: 0 全部 | 1 文本 | 2 代码 | 3 图片 | 4 链接 | 5 文件 | 6 收藏 | 7 百宝箱

local function category_of(entry)
  if entry.kind == "image" then return "image" end
  if entry.kind == "files" then return "files" end
  if entry.sub == "path" and settings.tabs_files ~= false then return "files" end
  if entry.sub == "url" and settings.tabs_links ~= false then return "url" end
  if entry.sub == "code" and settings.tabs_code ~= false then return "code" end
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
  if filter == 6 then return entry.pinned == true end
  local k = category_of(entry)
  if filter == 1 then return k == "text" end
  if filter == 2 then return k == "code" end
  if filter == 3 then return entry.kind == "image" end
  if filter == 4 then return k == "url" end
  if filter == 5 then return k == "files" end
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

local function filtered_and_counts(history, query, filter, hub_cat)
  local tokens = parse_query_tokens(query)
  local hc = hub_cat or 0
  local pinned, rest, hub_matches = {}, {}, {}
  local c0, c1, c2, c3, c4, c5, c6, c7 = 0, 0, 0, 0, 0, 0, 0, 0

  for _, entry in ipairs(history) do
    if query_matches(entry, tokens) then
      c0 = c0 + 1
      local k = category_of(entry)
      if k == "text" then c1 = c1 + 1
      elseif k == "code" then c2 = c2 + 1
      elseif k == "image" then c3 = c3 + 1
      elseif k == "url" then c4 = c4 + 1
      elseif k == "files" then c5 = c5 + 1 end
      if entry.pinned then c6 = c6 + 1 end
      if filter ~= 7 and tab_matches(entry, filter) then
        if entry.pinned then pinned[#pinned + 1] = entry
        else rest[#rest + 1] = entry end
      end
    end
  end

  if settings.tabs_hub ~= false then
    local hub = build_hub_entries()
    for i = 1, #hub do
      local item = hub[i]
      if query_matches(item, tokens) then
        c7 = c7 + 1
        if filter == 7 then
          if hc == 0 or item.hcat == hc then
            hub_matches[#hub_matches + 1] = item
          end
        elseif filter == 0 and #tokens > 0 then
          -- Surface matching Content Hub templates/phrases/symbols/kaomoji in All search!
          hub_matches[#hub_matches + 1] = item
        end
      end
    end
  end

  local out_list
  if filter == 7 then
    out_list = hub_matches
  else
    for _, entry in ipairs(rest) do pinned[#pinned + 1] = entry end
    for _, item in ipairs(hub_matches) do pinned[#pinned + 1] = item end
    out_list = pinned
  end

  local tc = string.format("%d,%d,%d,%d,%d,%d,%d,%d", c0, c1, c2, c3, c4, c5, c6, c7)
  return out_list, tc
end

local function filtered(history, query, filter, hub_cat)
  local list = filtered_and_counts(history, query, filter, hub_cat)
  return list
end

local function placeholder(query, filter)
  if query and query ~= "" and query ~= "/" then
    return "未找到匹配内容 · 试试拼音首字母或切换「百宝箱」"
  end
  if filter == 6 then
    return "暂无收藏记录 · 选中任意条目按 Ctrl+P 或点 ★ 即可永久收藏"
  end
  if filter and filter ~= 0 then
    return "当前分类暂无记录 · 可点顶栏「+」新建或切至「百宝箱」"
  end
  if settings.paused then
    return "剪贴板记录已暂停 · 点击右上角 ▶ 恢复，或切至「百宝箱」使用常用语"
  end
  return "剪贴板历史为空 · 复制文本/代码/图片/文件即自动归档，或切至「百宝箱」使用模板与符号"
end

local function list_command(history, query, filter, hub_cat)
  local list, tc = filtered_and_counts(history, query, filter, hub_cat)
  local undo_cnt = last_undo and last_undo.removed_count or 0
  local items = {}
  if #list == 0 then
    items[1] = {
      text = placeholder(query, filter),
      comment = "",
      label = encode_fields({
        kind = "placeholder",
        tc = tc,
        hc = (filter == 7 and hub_cat and hub_cat > 0) and hub_cat or nil,
        undo = undo_cnt > 0 and undo_cnt or nil,
      }, false),
    }
  else
    local count = math.min(#list, MAX_EMIT)
    for i = 1, count do
      local entry = list[i]
      local shown = entry.preview
      if shown == "" then shown = rich_preview(entry.text, settings.preview_chars, true) end
      local probe = entry.text ~= "" and entry.text or shown
      local secret = (entry.kind ~= "hub") and (entry.secret or is_secret(probe))
      if secret and settings.secret_mode == "mask" then
        shown = mask_secret(shown)
      end
      local tag = secret and "敏感" or tag_of(entry)
      items[i] = {
        text = shown,
        comment = tag,
        label = cached_label_of(
          entry,
          i == 1 and tc or nil,
          (i == 1 and filter == 7) and (hub_cat or 0) or nil,
          i == 1 and undo_cnt or nil
        ),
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
                                state.filter or filter or 0,
                                state.hub_cat or 0) }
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
    local list = filtered(history, state.query, state.filter, state.hub_cat)
    local target = list[index + 1]
    if target and target.kind ~= "hub" then return target end
  end
  return nil
end

local function clone_hub_to_history(history, hub_item, pin)
  create_seq = create_seq + 1
  local ts = now_ms()
  local sub, lang, otp = hub_item.sub, hub_item.lang or "", ""
  if sub == "phrase" then
    sub, lang, otp = classify_text(hub_item.text)
    lang = lang or ""
    otp = otp or ""
  end
  local cloned = {
    id = string.format("user-%d-%d", ts, create_seq),
    kind = "text",
    sub = sub,
    lang = lang,
    otp = otp,
    hcat = 0,
    text = hub_item.text,
    preview = rich_preview(hub_item.text, settings.preview_chars, true),
    text_file = "", html_file = "", rtf_file = "", files_file = "",
    image_file = "", thumb_file = "", color = "",
    app = "百宝箱收藏", app_path = "",
    note = hub_item.note or "",
    url = "", url_title = "", ocr = "",
    img_w = 0, img_h = 0, file_count = 0,
    time = ts, bytes = #hub_item.text, use = 1,
    pinned = pin == true,
  }
  table.insert(history, 1, cloned)
  prune(history)
  save(history)
  return cloned
end

local function apply_command(state, fields)
  local op = fields.op
  if op == "set_paused" then
    settings.paused = fields.value == "1"
    return
  elseif op == "hub_cat" then
    state.hub_cat = math.max(0, math.min(4, n(fields, "cat")))
    return
  end

  local history = load()
  if op == "undo" then
    if last_undo and last_undo.snapshot then
      local restored = last_undo.snapshot
      last_undo = nil
      save(restored)
    end
  elseif op == "create" then
    local text = fields.text or ""
    if text ~= "" then
      create_seq = create_seq + 1
      local ts = n(fields, "time")
      if ts == 0 then ts = now_ms() end
      local id = (fields.id and fields.id ~= "") and fields.id
                 or string.format("custom-%d-%d", ts, create_seq)
      local sub, lang, otp = classify_text(text)
      if text:find("{{", 1, true) and text:find("}}", 1, true) then
        sub = "template"
      end
      remember({
        id = id,
        kind = "text",
        sub = sub,
        lang = lang or "",
        otp = otp or "",
        text = text,
        preview = rich_preview(text, settings.preview_chars, true),
        text_file = fields.text_file or "",
        note = fields.note or "",
        app = (fields.app and fields.app ~= "") and fields.app or "手动新建",
        time = tostring(ts),
        bytes = tostring(#text),
        pinned = fields.pinned ~= "0" and "1" or "",
      })
    end
  elseif op == "note" then
    local entry = resolve_target(history, state, fields)
    if entry then
      entry.note = fields.text or ""
      invalidate_entry(entry)
      save(history)
    elseif fields.id and find_hub_entry(fields.id) then
      local cloned = clone_hub_to_history(history, find_hub_entry(fields.id), true)
      cloned.note = fields.text or cloned.note
      invalidate_entry(cloned)
      save(history)
    end
  elseif op == "edit" then
    local entry = resolve_target(history, state, fields)
    if not entry and fields.id and find_hub_entry(fields.id) then
      entry = clone_hub_to_history(history, find_hub_entry(fields.id), true)
    end
    if entry then
      local text = fields.text or ""
      entry.text = text
      entry.preview = rich_preview(
        text ~= "" and text or (fields.preview or ""),
        settings.preview_chars, true)
      entry.text_file = fields.text_file or entry.text_file
      local probe = text ~= "" and text or entry.preview
      local sub, lang, otp = classify_text(probe)
      if probe:find("{{", 1, true) and probe:find("}}", 1, true) then
        sub = "template"
      end
      entry.sub = (fields.sub and fields.sub ~= "") and fields.sub or sub
      entry.lang = lang or ""
      entry.otp = otp or ""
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
    local ordered_ids = {}
    for id in (fields.ids or ""):gmatch("[^,]+") do
      ids[id] = true
      ordered_ids[#ordered_ids + 1] = id
    end
    local action = fields.action or "delete"
    if action == "pin" then
      -- Also allow pinning built-in Content Hub items into Favorites!
      for i = 1, #ordered_ids do
        local hub_item = find_hub_entry(ordered_ids[i])
        if hub_item and not find_entry(history, ordered_ids[i]) then
          clone_hub_to_history(history, hub_item, fields.value ~= "0")
        end
      end
      for _, entry in ipairs(history) do
        if ids[entry.id] then
          entry.pinned = fields.value ~= "0"
          invalidate_entry(entry)
        end
      end
      save(history)
    else
      local snap = clone_history_snapshot(history)
      local kept = {}
      local removed = 0
      for _, entry in ipairs(history) do
        if ids[entry.id] then
          removed = removed + 1
        else
          kept[#kept + 1] = entry
        end
      end
      if removed > 0 then
        last_undo = { snapshot = snap, removed_count = removed }
      end
      save(kept)
    end
  elseif op == "clear_unpinned" then
    local snap = clone_history_snapshot(history)
    local kept = {}
    local removed = 0
    for _, entry in ipairs(history) do
      if entry.pinned then
        kept[#kept + 1] = entry
      else
        removed = removed + 1
      end
    end
    if removed > 0 then
      last_undo = { snapshot = snap, removed_count = removed }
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
      last_undo = { snapshot = clone_history_snapshot(history), removed_count = 1 }
      table.remove(history, index)
      save(history)
    end
  end
end

-- ---- plugin entry points --------------------------------------------------

function pime.init(config)
  cached_raw = nil
  cached_history = nil
  cached_custom_hub = nil
  hub_entries_cache = nil
  local s = config and config.settings
  if type(s) ~= "table" then return end
  if type(s.enabled) == "boolean" then settings.enabled = s.enabled end
  if type(s.paused) == "boolean" then settings.paused = s.paused end
  if type(s.panel_layout) == "string" then settings.panel_layout = s.panel_layout end
  if type(s.max_items) == "number" and s.max_items >= 1 then
    settings.max_items = math.floor(s.max_items)
  end
  if type(s.retention_days) == "number" and s.retention_days >= 0 then
    settings.retention_days = math.floor(s.retention_days)
  end
  if type(s.preview_chars) == "number" and s.preview_chars >= 8 then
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
  if type(s.tabs_code) == "boolean" then settings.tabs_code = s.tabs_code end
  if type(s.tabs_images) == "boolean" then settings.tabs_images = s.tabs_images end
  if type(s.tabs_links) == "boolean" then settings.tabs_links = s.tabs_links end
  if type(s.tabs_files) == "boolean" then settings.tabs_files = s.tabs_files end
  if type(s.tabs_pinned) == "boolean" then settings.tabs_pinned = s.tabs_pinned end
  if type(s.tabs_hub) == "boolean" then settings.tabs_hub = s.tabs_hub end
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
  if state.hub_cat == nil then state.hub_cat = 0 end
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
            preview = rich_preview(event.text, settings.preview_chars, true),
          })
        end
      end
      return empty(state)
    elseif action == 1 then
      state.query = ""
      state.filter = 0
      state.hub_cat = 0
      return emit_list(state, load(), 0)
    elseif action == 3 then
      state.query = event.text or ""
      return emit_list(state, load(), state.filter)
    elseif action == 6 then
      state.filter = event.filter or 0
      if state.filter ~= 7 then state.hub_cat = 0 end
      return emit_list(state, load(), state.filter)
    elseif action == 7 then
      local fields = decode_fields(event.text)
      apply_command(state, fields)
      if state.open then return emit_list(state, load(), state.filter) end
      return empty(state)
    elseif action == 4 or action == 5 then
      local history = load()
      local list = filtered(history, state.query, state.filter, state.hub_cat)
      local entry = list[(event.index or 0) + 1]
      if entry then
        if entry.kind == "hub" then
          if action == 4 then
            clone_hub_to_history(history, entry, true)
          end
        elseif action == 4 then
          entry.pinned = not entry.pinned
          invalidate_entry(entry)
          save(history)
        else
          local snap = clone_history_snapshot(history)
          for i = #history, 1, -1 do
            if history[i] == entry then
              table.remove(history, i)
              last_undo = { snapshot = snap, removed_count = 1 }
              break
            end
          end
          save(history)
        end
      end
      return emit_list(state, load(), state.filter)
    elseif action == 2 then
      state.open = false
      state.query = ""
      state.filter = 0
      state.hub_cat = 0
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
    local list = filtered(history, state.query, state.filter, state.hub_cat)
    local index = event.index
    local entry = type(index) == "number" and list[index + 1] or nil
    state.open = false
    state.query = ""
    state.filter = 0
    state.hub_cat = 0
    local out = empty(state)
    out.handled = true
    if entry and entry.kind ~= "placeholder" then
      local has_tpl = entry.sub == "template" or
                      (type(entry.text) == "string" and
                       entry.text:find("{{", 1, true) ~= nil and
                       entry.text:find("}}", 1, true) ~= nil)
      if (entry.kind == "text" or entry.kind == "hub") and
         entry.text ~= "" and not has_tpl then
        out.commands = { { type = "commit", text = entry.text } }
      else
        out.commands = { { type = "commit",
                           text = encode_fields(meta_fields(entry, nil, nil, nil), true) } }
      end
      if entry.kind ~= "hub" then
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
      state.hub_cat = 0
      local out = empty(state)
      out.handled = true
      out.commands = { { type = "hide_candidates" } }
      return out
    end
    if keycode == 33 or keycode == 34 or keycode == 38 or keycode == 40 then
      local out = empty(state)
      out.handled = true
      out.commands = { list_command(load(), state.query, state.filter, state.hub_cat) }
      return out
    end
    state.open = false
    state.query = ""
    state.filter = 0
    state.hub_cat = 0
    return empty(state)
  end

  if event.type == "text" or event.type == "reset" then
    state.open = false
    state.query = ""
    state.filter = 0
    state.hub_cat = 0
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
  cached_custom_hub = nil
  hub_entries_cache = nil
  last_undo = nil
end
