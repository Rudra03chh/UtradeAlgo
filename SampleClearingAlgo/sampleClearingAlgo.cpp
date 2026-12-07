#include "sampleClearingAlgo.h"
#include "apiConstants.h"
#include <chrono>
#include <map>


#define PERCENTAGE_MULTIPLIER 10000.0

// Flag used for sending custom data to API
#define SEND_CUSTOM_DATA 0

SBA::Bidding::Bidding(API2::StrategyParameters *params) : API2::SGContext(params, "sampleClearingAlgo"),                                                     
                                                          
                                                          _isTraded(false),
                                                          _modify(false),
                                                          _terminateCheck(false)                                                         
{
  API2::UserParams *customParams = (API2::UserParams *)params->getInfo();
  DEBUG_MESSAGE(reqQryDebugLog(), "Object Creation");
  if (!setInternalParameters(customParams, _params))
  {
    DEBUG_MESSAGE(reqQryDebugLog(), "Parameters not set from front end");
    terminateStrategyComment(API2::CONSTANTS::
                                 RSP_StrategyComment_STRATEGY_ERROR_STATE);
    return;
  }

  try
  { 
    // onCMDTerminateStartegy();
    // readFile();
    registerSymbols();
    // onCMDTerminateStartegy();
    // validateParameters();
  }
  catch (API2::MarketDataSubscriptionFailedException &e)
  {
    DEBUG_MESSAGE(reqQryDebugLog(), "TBT subscription Failed");
    terminateStrategyComment(API2::CONSTANTS::
                                 RSP_StrategyComment_STRATEGY_ERROR_STATE);
    return;
  }
  catch (API2::InstrumentNotFoundException &e)
  {
    DEBUG_MESSAGE(reqQryDebugLog(), "Instrument Not Found");
    DEBUG_MESSAGE(reqQryDebugLog(),"My log Rud");
    terminateStrategyComment(API2::CONSTANTS::
                                 RSP_StrategyComment_STRATEGY_ERROR_STATE);
    return;
  }
  catch (std::exception &e)
  {
    DEBUG_MESSAGE(reqQryDebugLog(), "standard exception raised");
    terminateStrategyComment(API2::CONSTANTS::
                                 RSP_StrategyComment_STRATEGY_ERROR_STATE);
    return;
  }

  // onCMDTerminateStartegy();
    // terminateStrategyComment(API2::CONSTANTS::
    //                              RSP_StrategyComment_STRATEGY_ERROR_STATE);
  // return;
  DEBUG_VARSHOW(reqQryDebugLog(),"marketId",temp_instrument->getStaticData()->marketId);
  _algoIdSet.insert(temp_instrument->getStaticData()->marketId);
  

  // Read Algo ID from Conf File
  readConfForAlgoid("SAMPLE_BIDDING", "SampleBidding.txt", "_ALGO_ID", true);

  // if(!createOrderIds())
  // {
  //   return;
  // }
  
  DEBUG_MESSAGE(reqQryDebugLog(), "End of sgInterface");

  

#if INVOKING_API
  runCashFut();
#endif
}

bool SBA::Bidding::setInternalParameters(API2::UserParams *customParams, SBA::FrontEndParameters &params)
{
   SIGNED_LONG up_hedge_point,down_hedge_point,_refiv,gm_thr,strike,down_po_change,up_po_change;
  FILL_PARAMS("SYMBOL LEG1",params.symbolLeg_1);

  FILL_PARAMS("singleOrderLimit",params.singleOrderLimit);

  FILL_PARAMS("Trader Name",params.name);
  FILL_PARAMS("File Name",params.filename);
  FILL_PARAMS("Acc Detail 1",params.account);
  FILL_PARAMS("UpHedge Limit",up_hedge_point);
  FILL_PARAMS("DownHedge Limit",down_hedge_point);
  FILL_PARAMS("DownHedge PO Change",down_po_change);
  FILL_PARAMS("UpHedge PO Change",up_po_change);
  FILL_PARAMS("Ref IV",_refiv);
  FILL_PARAMS("Gamma Threshold",gm_thr);
  char _run,_atmtoggle;
  FILL_PARAMS("ATMToggle",_atmtoggle);
  FILL_PARAMS("Strike",strike);
  params.gamma_threshold=gm_thr;
  params.gamma_threshold/=100;
  params.Strike = strike;
  params.AtmToggle =(bool) _atmtoggle;
  params.up_po_change = up_po_change;
  params.down_po_change = down_po_change;
  // params.HedgeStrike*=100;
  
  char _pricefound;

  char _forward_hedge;
  FILL_PARAMS("Run", _run);
  FILL_PARAMS("Forward Hedging",_forward_hedge);
  params.forward_hedge=(bool)_forward_hedge;
  params.run = (bool)_run;
  
  SIGNED_LONG num;
  FILL_PARAMS("Threshold",num);
  num*=1000; // Threshold entered in lakhs of rupees (e.g. 2 -> Rs 2,00,000)
  params.threshold=num;
  // params.threshold/=100;
  params.up_hedge_point=up_hedge_point;
  params.down_hedge_point=down_hedge_point;
  params.up_hedge_point/=100;
  params.down_hedge_point/=100;
  params.ref_iv=_refiv;
  params.ref_iv/=100;

  params.strategyId=customParams->getStrategyId();
  std::unordered_map<std::string, std::string> monmap = {
        {"JAN", "01"}, {"FEB", "02"}, {"MAR", "03"},
        {"APR", "04"}, {"MAY", "05"}, {"JUN", "06"},
        {"JUL", "07"}, {"AUG", "08"}, {"SEP", "09"},
        {"OCT", "10"}, {"NOV", "11"}, {"DEC", "12"}
    };
  monMap=monmap;
  if(params.ref_iv<0) return false;
  if(params.down_hedge_point<=params.up_hedge_point) return false;
    
  dump(params);

  return true;
}

void SBA::Bidding::dump(SBA::FrontEndParameters &params)
{

  DEBUG_VARSHOW(reqQryDebugLog(),"Trader Name",params.name);
  DEBUG_VARSHOW(reqQryDebugLog(),"Filename",params.filename);
  
  DEBUG_VARSHOW(reqQryDebugLog(),"SYMBOL LEG1",params.symbolLeg_1);

  DEBUG_VARSHOW(reqQryDebugLog(),"Maximum Order Limit",params.singleOrderLimit);
  DEBUG_VARSHOW(reqQryDebugLog(),"Ref iv",params.ref_iv);
  DEBUG_VARSHOW(reqQryDebugLog(),"Forward Hedging",params.forward_hedge);

  DEBUG_VARSHOW(reqQryDebugLog(),"Up hedge point",params.up_hedge_point);
  DEBUG_VARSHOW(reqQryDebugLog(),"Down hedge point",params.down_hedge_point);
  DEBUG_VARSHOW(reqQryDebugLog(),"Down Po Change",params.down_po_change);
  DEBUG_VARSHOW(reqQryDebugLog(),"Up Po Change",params.up_po_change);
  DEBUG_VARSHOW(reqQryDebugLog(),"Atm Toggle",params.AtmToggle);
  DEBUG_VARSHOW(reqQryDebugLog(),"Strike",params.HedgeStrike);
  DEBUG_VARSHOW(reqQryDebugLog(),"Strike",params.Strike);






}

void SBA::Bidding::mapModifiedParameters()
{
  

  _params.threshold=_modParams.threshold;
  _params.gamma_threshold=_modParams.gamma_threshold;
  _params.run=_modParams.run;
  _params.singleOrderLimit = _modParams.singleOrderLimit;
  _params.up_hedge_point=_modParams.up_hedge_point;
  _params.down_hedge_point= _modParams.down_hedge_point;
  _params.up_po_change=_modParams.up_po_change;
  _params.down_po_change=_modParams.down_po_change;
  _params.forward_hedge=_modParams.forward_hedge;
  _params.AtmToggle=_modParams.AtmToggle;
  _params.Strike=_modParams.Strike;
  _params.ref_iv = _modParams.ref_iv;
  _params.HedgeStrike = _modParams.HedgeStrike;
  


  dump(_params);

}
std::string SBA::Bidding::to_lowercase_name( std::string& str) {
    std::string final = "";
    for (char c : str) {
        if (std::isalpha(c)) {
            final += std::tolower(c);
        }
    }
    return final;
}

std::string SBA::Bidding::conversion(const std::string& str) {
    std::string s = "";
    for (char c : str) {
        if (c == '-') continue;
        s += std::toupper(c);
        if (s.size() == 5) break;
    }
    return s;
}

SIGNED_LONG SBA::Bidding::MaxCalc(){
  SIGNED_LONG mx=-1e9;
  for(auto it:mp){
    mx=std::max(mx,abs(mp[it.first]->position)/(mp[it.first]->lot_size));
  }
  return mx;
}

void SBA::Bidding::replaceAll(std::string& subject, const std::string& target, const std::string& replacement) {
    if (target.empty()) return;  // Step 1: guard against empty target
    UNSIGNED_LONG pos = 0;
    while ((pos = subject.find(target, pos)) != std::string::npos) {
        subject.replace(pos, target.length(), replacement);
        pos += replacement.length();
    }
}

// void SBA::Bidding::ModifyPerCut(){
//   for(auto &it : CE_Position){
//     SIGNED_LONG delta=(tot_CE_position[it.first]*_params.perPosCut-tot_CE_position[it.first]*InitPosPerCut)/100;
//     CE_Position[it.first]+=delta;
//   }
//   for(auto &it : PE_Position){
//     SIGNED_LONG delta=(tot_PE_position[it.first]*_params.perPosCut-tot_PE_position[it.first]*InitPosPerCut)/100;
//     PE_Position[it.first]+=delta;
//   }
//   for(auto &it : Fut_Position){
//     SIGNED_LONG delta=(tot_Fut_position[it.first]*_params.perPosCut-tot_Fut_position[it.first]*InitPosPerCut)/100;
//     Fut_Position[it.first]+=delta;
//   }
// }


void SBA::Bidding::Init_position_var(){
  InitPosPerCut=_params.perPosCut;

}

bool SBA::Bidding::check(){
  
  for(auto &it:mp){
    if(mp[it.first]->position) return false;
  }
  return true;
}

std::string SBA::Bidding::epochToYYYYMMDD(std::string epochStr)
{

  long long epoch_ll=std::stoll(epochStr)+ (long)315532800;
  time_t epoch = static_cast<time_t>(epoch_ll);
  
  std::tm *tmPtr = std::gmtime(&epoch);  // Use gmtime if it's UTC; use localtime for local TZ

  std::ostringstream oss;
  oss << std::put_time(tmPtr, "%Y%m%d"); // Format as YYYYMMDD
  return oss.str();
}

bool SBA::Bidding::is_valid_strike(std::string& underLying ,std::string& expDate,long strikegap){

  std::vector<long>num;
  bool flag=true;
  std::ifstream file("/home/utrade/Utrade/muTrade_3.0_Linux_Converge/configs_bg/fo_contract_stream_info.csv");
  // std::ifstream file("/home/utrade/Utrade/muTrade_3.0_Linux_Converge/configs_bg/fo_contract_stream_info.csv");

  if (!file.is_open()) {
      std::cerr << "Unable to open file!" << std::endl;
      return false;
  }
  // DEBUG_MESSAGE(reqQryDebugLog(), "fo_contract is opened")
  std::string line;
  std::string nearestDate = "";
  long minDate = std::numeric_limits<long>::max();

  while (std::getline(file, line)) {
      std::stringstream ss(line);
      std::string token;
      std::vector<std::string> tokens;

      // Split by comma
      while (std::getline(ss, token, ',')) {
          tokens.push_back(token);
      }

      // Check if the row has enough columns
      if (tokens.size() < 8) continue;

      std::string dateStr = epochToYYYYMMDD(tokens[5]);
      
      
      
      
      // Date check
      if (tokens[4] == underLying && tokens[7] == "CE" && dateStr == expDate) {
      
        long strike_val = std::stol(tokens[6]);
        num.push_back(strike_val);
      }
  }
  file.close();
  // DEBUG_VARSHOW(reqQryDebugLog(), "nearestDate", nearestDate);
  // return nearestDate;
  if(num.size()==0) return false;
  if(num.size()) sort(num.begin(),num.end());
  long min_diff=1e9;
  for(int i=0;i<num.size()-1;i++){
    min_diff= std::min(num[i+1]-num[i],min_diff);
  }
  DEBUG_VARSHOW(reqQryDebugLog(),"Strike Gap min",min_diff);
  // min_diff/=100;
  if(min_diff==0) return false;
  if(strikegap%min_diff) flag=false;
  return flag;  

}
void SBA::Bidding::read_portfolio_csv(){
  SIGNED_LONG lotSize = temp_instrument->getStaticData()->marketLot;

  try{
    std::string filepath="/home/utrade/Utrade/muTrade_3.0_Linux_Converge/mnt_NEOTRDBO/" +_params.name+"/"+ _params.filename+".csv";
    // std::string filepath="/home/utrade/Utrade/muTrade_3.0_Linux_Converge/" +_params.name+"/"+ _params.filename+".csv";

    
    DEBUG_VARSHOW(reqQryDebugLog(),"filename",filepath);
    std::ifstream file(filepath);
    if (!file.is_open()) {
        DEBUG_MESSAGE(reqQryDebugLog(), "Portfolio file does not exist");
        onCMDTerminateStartegy();
        return;
    }
    DEBUG_MESSAGE(reqQryDebugLog(),"working fine");
    // std::vector<std::vector<std::string>> v;
    std::string line;
    // std::getline(file,line);
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        std::vector<std::string> row;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, ',')) {
            cell.erase(std::remove(cell.begin(), cell.end(), ' '), cell.end());
            
            row.push_back(cell);
            DEBUG_VARSHOW(reqQryDebugLog(),"each cell",cell);
        }
        if(row.size()!=5&&row.size()!=6){
          // DEBUG_VARSHOW(reqQryDebugLog(),"size",)
          DEBUG_MESSAGE(reqQryDebugLog(), "Portfolio file created has wrong input");
        terminateStrategyComment(API2::CONSTANTS::
                                  RSP_StrategyComment_STRATEGY_ERROR_STATE);
        }
        else{

          inst_params *temp = new inst_params;
          double val=-1;
          temp->name=row[0];
          temp->expiry=row[1];
          temp->strike=std::stoll(row[2]);
          temp->option_type=row[3];
          temp->position=std::stoll(row[4]);
          if(temp->position%lotSize!=0){
            DEBUG_MESSAGE(reqQryDebugLog(), "Position should be in multiples of lot size");
            onCMDTerminateStartegy();
            return;
          }
          if(row.size()==6) {
            val=std::stod(row[5]);
            temp->price=val*100;
          }
          else temp->price=-1;
          
        
          mp[mp.size()]=temp;
          // tot_inst++;
        
        }
        // v.push_back(row);
    }
    file.close();
  }
  catch (const std::exception &e) {
        std::cerr << "Exception in get_future_price: " << e.what() << "\n";
        DEBUG_MESSAGE(reqQryDebugLog(), "Exception in getting the file initial file");
        // terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
        onCMDTerminateStartegy();
        return ;
    }
}

// Dumps the live position (mp[i]->position, fill-updated in onFilled/onPartialFill)
// in the same format read_portfolio_csv() reads: name,expiry,strike,option_type,
// position,price (price in rupees, no header row). Always overwrites the same
// "UpdatedPortfolio.csv" file next to the original trader-position file, so the
// latest snapshot on stop is the only copy kept.
void SBA::Bidding::dumpPosition(){
  try{
    std::string filepath="/home/utrade/Utrade/muTrade_3.0_Linux_Converge/mnt/qa_team/mnt_NEOTRDBO/"
                          +_params.name+"/UpdatedPortfolio.csv";
    std::ofstream file(filepath, std::ios::trunc);
    if(!file.is_open()){
      DEBUG_MESSAGE(reqQryDebugLog(), "dumpPosition: cannot open UpdatedPortfolio.csv");
      return;
    }

    SIGNED_LONG sz=mp.size();
    for(SIGNED_LONG i=0;i<sz;i++){
      inst_params *temp=mp[i];
      if(!temp) continue;
      double priceRupees = temp->price/100.0;
      file << temp->name        << ","
           << temp->expiry      << ","
           << temp->strike      << ","
           << temp->option_type << ","
           << temp->position    << ","
           << priceRupees       << "\n";
    }

    file.flush();
    file.close();
    DEBUG_VARSHOW(reqQryDebugLog(), "Position dumped to", filepath);
  }
  catch (const std::exception &e) {
    std::cerr << "Exception in dumpPosition: " << e.what() << "\n";
    DEBUG_MESSAGE(reqQryDebugLog(), "Exception in dumpPosition");
  }
}

void SBA::Bidding::create_Instruments(){
  int sz=mp.size();
  for(SIGNED_LONG i=0;i<sz;i++){
    inst_params *temp=mp[i];
    double value=-1;
    if(temp->option_type=="XX"){
      std::string s="DEFAULT NSEFO "+temp->name+" " +temp->expiry;
      
      Instrument[i]=createNewInstrument(s,true);
      strike_match[std::to_string(temp->strike)+temp->expiry+temp->option_type]=i;

      DEBUG_VARSHOW(reqQryDebugLog(),"Security",s);
      DEBUG_VARSHOW(reqQryDebugLog(),"Security Id",Instrument[i]->getStaticData()->securityId);
      
      mp[i]->lot_size=Instrument[i]->getStaticData()->marketLot;
      
      
      MarketData[i]=reqQryUpdateMarketData(Instrument[i]->getSymbolId());
      value=MarketData[i]->getClosePrice();
      DEBUG_VARSHOW(reqQryDebugLog(),"expiry",temp->expiry);
      DEBUG_VARSHOW(reqQryDebugLog(),"option type",temp->option_type);
      DEBUG_VARSHOW(reqQryDebugLog(),"strike",temp->strike);
      DEBUG_VARSHOW(reqQryDebugLog(),"Close Price",value);
      DEBUG_VARSHOW(reqQryDebugLog(),"Previous close price present",mp[i]->price);
      if(mp[i]->price==-1) mp[i]->price=MarketData[i]->getClosePrice();
    }
    else if(temp->option_type=="CE"){
      std::string s="DEFAULT NSEFO "+temp->name+" " +temp->expiry+" "+std::to_string(temp->strike)+" "+temp->option_type[0];
      
      Instrument[i]=createNewInstrument(s,true);
      strike_match[std::to_string(temp->strike)+temp->expiry+temp->option_type]=i;

      DEBUG_VARSHOW(reqQryDebugLog(),"Security",s);
      DEBUG_VARSHOW(reqQryDebugLog(),"Security Id",Instrument[i]->getStaticData()->securityId);



      mp[i]->lot_size=Instrument[i]->getStaticData()->marketLot;
      MarketData[i]=reqQryUpdateMarketData(Instrument[i]->getSymbolId());
      value=MarketData[i]->getClosePrice();
      DEBUG_VARSHOW(reqQryDebugLog(),"expiry",temp->expiry);
      DEBUG_VARSHOW(reqQryDebugLog(),"option type",temp->option_type);
      DEBUG_VARSHOW(reqQryDebugLog(),"strike",temp->strike);
      DEBUG_VARSHOW(reqQryDebugLog(),"Close Price",value);
      DEBUG_VARSHOW(reqQryDebugLog(),"Previous close price present",mp[i]->price);
      if(mp[i]->price==-1) mp[i]->price=MarketData[i]->getClosePrice();

    }
    else{
      std::string s="DEFAULT NSEFO "+temp->name+" " +temp->expiry+" "+std::to_string(temp->strike)+" "+temp->option_type[0];
      
      strike_match[std::to_string(temp->strike)+temp->expiry+temp->option_type]=i;
      Instrument[i]=createNewInstrument(s,true);

      DEBUG_VARSHOW(reqQryDebugLog(),"Security",s);
      DEBUG_VARSHOW(reqQryDebugLog(),"Security Id",Instrument[i]->getStaticData()->securityId);

      mp[i]->lot_size=Instrument[i]->getStaticData()->marketLot;
      MarketData[i]=reqQryUpdateMarketData(Instrument[i]->getSymbolId());
      value=MarketData[i]->getClosePrice();
      DEBUG_VARSHOW(reqQryDebugLog(),"expiry",temp->expiry);
      DEBUG_VARSHOW(reqQryDebugLog(),"option type",temp->option_type);
      DEBUG_VARSHOW(reqQryDebugLog(),"strike",temp->strike);
      DEBUG_VARSHOW(reqQryDebugLog(),"Close Price",value);
      DEBUG_VARSHOW(reqQryDebugLog(),"Previous close price present",mp[i]->price);
      if(mp[i]->price==-1) mp[i]->price=MarketData[i]->getClosePrice();


    }
    Position[i]=temp->position;
    API2::COMMON::OrderWrapper longOrder = API2::COMMON::OrderWrapperAPI(
                                                          Instrument[i],
                                                          API2::CONSTANTS::CMD_OrderMode_BUY,
                                                          this,
                                                          _params.account
                                                          );
    API2::COMMON::OrderWrapper shortOrder = API2::COMMON::OrderWrapperAPI(
                                                          Instrument[i],
                                                          API2::CONSTANTS::CMD_OrderMode_SELL,
                                                          this,
                                                          _params.account
                                                         );

    OrderWrapper[i]=std::make_pair(longOrder,shortOrder);
  }
}


void SBA::Bidding:: readPosition()
{

}

void SBA::Bidding::display_greeks(){
  DEBUG_MESSAGE(reqQryDebugLog(),"Inside display Greeks");
  DEBUG_VARSHOW(reqQryDebugLog(),"delta",_params.delta);
  DEBUG_VARSHOW(reqQryDebugLog(),"gamma",_params.gamma);
  DEBUG_VARSHOW(reqQryDebugLog(),"vega",_params.vega);
  DEBUG_VARSHOW(reqQryDebugLog(),"theta",_params.theta);
  DEBUG_VARSHOW(reqQryDebugLog(),"Portfolio Ask",_params.ask);
  DEBUG_VARSHOW(reqQryDebugLog(),"Portfolio Bid",_params.bid);
  DEBUG_VARSHOW(reqQryDebugLog(),"Portfolio ltp",_params.ltp);
  DEBUG_VARSHOW(reqQryDebugLog(),"Total Qty",_params.totqty);
  DEBUG_VARSHOW(reqQryDebugLog(),"MTM",_params.mtm);
  DEBUG_VARSHOW(reqQryDebugLog(),"Points",_params.points);
  DEBUG_VARSHOW(reqQryDebugLog(),"Down_Hedge_Point",_params.down_hedge_point);
  DEBUG_VARSHOW(reqQryDebugLog(),"Up_Hedge_Point",_params.up_hedge_point);







  std::list<std::string> list;
  std::string str="";
  str = "theta:" + std::to_string((double)_params.theta*100);
  list.push_back(str);
  str = "vega:" + std::to_string((double)_params.vega*100);
  list.push_back(str);
  str = "delta:" + std::to_string((double)_params.delta*100);
  list.push_back(str);
  str = "gamma:" + std::to_string(((double)_params.gamma*100));
  list.push_back(str);
  str = "Ask:" + std::to_string((double)_params.ask);
  list.push_back(str);
  str = "Bid:" + std::to_string((double)_params.bid);
  list.push_back(str);
  str = "LTP:" + std::to_string((double)_params.ltp);
  list.push_back(str);
  str = "Tot Qty:" + std::to_string((SIGNED_LONG)_params.totqty);
  list.push_back(str);
  str = "MTM:" + std::to_string((double)_params.mtm);
  list.push_back(str);
  str = "Price Found:" + std::to_string((bool)_params.Price_found*100);
  list.push_back(str);
  str = "Points:" + std::to_string((double)_params.points*100);
  list.push_back(str);
  str = "HedgeStrike:" + std::to_string((SIGNED_LONG)_params.HedgeStrike);
  list.push_back(str);
  std::string customData;

  if (!reqQrySendCustomResponse(customData, list, 0)) {
    DEBUG_MESSAGE(reqQryDebugLog(), "Unable to send custom response to frontend");
  }


}
std::string SBA::Bidding::convert_expiry_to_name(std::string expiry){
    if (expiry.size() != 7) return "";  // invalid length

    std::string dayStr = expiry.substr(0, 2);      // "27"
    std::string monStr = expiry.substr(2, 3);      // "NOV"
    std::string year2 = expiry.substr(5, 2);       // "36"

    // map month abbreviations to number
    std::unordered_map<std::string, std::string> monmap = {
        {"JAN", "01"}, {"FEB", "02"}, {"MAR", "03"},
        {"APR", "04"}, {"MAY", "05"}, {"JUN", "06"},
        {"JUL", "07"}, {"AUG", "08"}, {"SEP", "09"},
        {"OCT", "10"}, {"NOV", "11"}, {"DEC", "12"}
    };

    auto it = monmap.find(monStr);
    if (it == monmap.end()) return "";  // invalid month

    std::string monNum = it->second;

    // Decide which century: for example, here I'll assume "00-99" maps to "2000-2099"
    std::string yearFull = "20" + year2;

    // Now build result in format YYYYMMDD
    std::string ans=yearFull+monNum+dayStr;
    // std::cout<<ans<<"\n";
    return ans;
}
std::string SBA::Bidding::convert_exp_name(std::string in){
      if (in.size() != 8) return "";  // invalid length

    std::string yearStr = in.substr(2, 2);      // "27"
    std::string monStr = in.substr(4, 2);      // "NOV"
    std::string dayStr = in.substr(6, 2);       // "36"

    // map month abbreviations to number
    std::unordered_map<std::string, std::string> monmap = {
    {"01", "JAN"}, {"02", "FEB"}, {"03", "MAR"},
    {"04", "APR"}, {"05", "MAY"}, {"06", "JUN"},
    {"07", "JUL"}, {"08", "AUG"}, {"09", "SEP"},
    {"10", "OCT"}, {"11", "NOV"}, {"12", "DEC"}
  };


    auto it = monmap.find(monStr);
    if (it == monmap.end()) return "";  // invalid month

    std::string monNum = it->second;

    // Decide which century: for example, here I'll assume "00-99" maps to "2000-2099"
    // std::string yearFull = yearStr;

    // Now build result in format YYYYMMDD
    std::string ans=dayStr+monNum+yearStr;
    // std::cout<<ans<<"\n";
    return ans;
}

// SIGNED_LONG SBA::Bidding::get_future_price(std::string name, std::string expiry) {
//     try {
//         SIGNED_LONG future_price = 0;
//         std::filesystem::path dir = "/home/utrade/Utrade/algo_utilities/InstrumentList/";
//         if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir)) {
//             std::cerr << "Not a valid directory: " << dir << "\n";
//             DEBUG_MESSAGE(reqQryDebugLog(), "Nearest Future file not found");
//             terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
//             return -1;
//         }

//         std::filesystem::path nearest_future_path;
//         std::string min_date = "99999999";

//         for (auto &entry : std::filesystem::directory_iterator(dir)) {
//             if (!entry.is_regular_file()) continue;

//             std::filesystem::path p = entry.path();
//             std::string fname = p.filename().string();
//             auto dotpos = fname.rfind('.');
//             std::string base = (dotpos == std::string::npos ? fname : fname.substr(0, dotpos)); 
//             size_t idx1 = base.find('_');

//             if (idx1 == std::string::npos || idx1 < 7) continue;

//             base = base.substr(0, idx1);
//             std::string symbol_name = base.substr(0, idx1 - 7);
//             std::string expiry_date = convert_expiry_to_name(base.substr(idx1 - 7));

//             if (name == symbol_name) {
//                 // SIGNED_LONG expiry_long = std::stol(expiry_date);
//                 if (expiry_date >= expiry && expiry_date < min_date) {
//                     min_date = expiry_date;
//                     nearest_future_path = p;
//                     DEBUG_VARSHOW(reqQryDebugLog(),"future_file",nearest_future_path);
//                 }
//             }
//         }
        
//         std::ifstream infile(nearest_future_path.string());
//         // DEBUG_VARSHOW(reqQryDebugLog(),"inFile",infile);

//         if (!infile) {
//             std::cerr << "Could not open file: " << nearest_future_path << "\n";
//             DEBUG_MESSAGE(reqQryDebugLog(), "Nearest Future file not found");
//             terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
//             return -1;
//         }

//         std::string line;
//         if (std::getline(infile, line)) {
//             // DEBUG_MESSAGE(reqQryDebugLog(),"Not getting in the loop")
//             std::string s=line;
            
//             while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
//               s.pop_back();
//             }

//             int sz=s.size();
//             std::string ans="";
//             // for(int i=0;i<s.size();i++){
//             //   DEBUG_VARSHOW2(reqQryDebugLog(),"index and char",i,s[i]);
//             // }
//             // DEBUG_VARSHOW(reqQryDebugLog(),"string contract symbol and size",s);
//             // DEBUG_VARSHOW(reqQryDebugLog(),"string size",sz);
            
//             API2::COMMON::Instrument *_instrumentleg = createNewInstrument(s, true);
            
//             DEBUG_MESSAGE(reqQryDebugLog(),"Instrument Found");
//             API2::COMMON::MktData *_mkdataleg = reqQryUpdateMarketData(_instrumentleg->getSymbolId());
//             DEBUG_VARSHOW(reqQryDebugLog(),"symbol id",_instrumentleg->getSymbolId());
//             DEBUG_MESSAGE(reqQryDebugLog(),"Market Data Found");
            
//             future_price = _mkdataleg->getLastTradePrice();
//             SIGNED_LONG fut_bid_price = _mkdataleg->getBidPrice(0);
//             SIGNED_LONG fut_ask_price = _mkdataleg->getAskPrice(0);


//             DEBUG_VARSHOW(reqQryDebugLog(),"Future Price",future_price);
//             // DEBUG_VARSHOW(reqQryDebugLog(),"Future Price",_instrumentleg->getStaticData()->securityId);
//             DEBUG_VARSHOW(reqQryDebugLog(),"Future Ask Price",fut_ask_price);
//             DEBUG_VARSHOW(reqQryDebugLog(),"Future Bid Price",fut_bid_price);

//         }

//         return future_price;
//     } catch (const std::exception &e) {
//         std::cerr << "Exception in get_future_price: " << e.what() << "\n";
//         DEBUG_MESSAGE(reqQryDebugLog(), "Exception in get_future_price");
//         terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
//         return -1;
//     }
// }

// double SBA::Bidding::get_underlying_price(std::string name, std::string expiry) {
//     try {
//         SIGNED_LONG future_price = get_future_price(name, expiry);
//         std::string exp_name = convert_exp_name(expiry);

//         std::string str = name + exp_name + ".txt";
//         DEBUG_VARSHOW2(reqQryDebugLog(),"1 future price 2 exp name",future_price,exp_name);
//         std::filesystem::path filepath = "/home/utrade/Utrade/algo_utilities/InstrumentList/" + str;

//         // DEBUG_VARSHOW(reqQryDebugLog(), "file folder", filepath);

//         std::ifstream infile(filepath.string());
//         if (!infile) {
//             DEBUG_MESSAGE(reqQryDebugLog(), "Underlying file not found");
//             terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
//             return -1;
//         }

//         std::string result = "";
//         SIGNED_LONG mn = 1e9;
//         double underlying_price;
//         double strike = -1;

//         std::string line;
//         while (std::getline(infile, line)) {
//             std::istringstream iss(line);
//             std::vector<std::string> words;
//             std::string w;
//             while (iss >> w) {
//                 words.push_back(w);
//             }

//             if (words.size() < 2) continue;

//             SIGNED_LONG strike_price = std::stoll(words[words.size() - 2]);
//             SIGNED_LONG diff = std::abs(future_price - strike_price);

//             if (diff < mn) {
//                 mn = diff;
//                 result = line;
//                 strike = strike_price / 100.0;
//             }
//         }
//         while (!result.empty() && std::isspace(static_cast<unsigned char>(result.back()))) {
//           result.pop_back();
//         }
        
//         std::string line1 = result;
//         std::string line2 = result;
//         line1[line1.size() - 1] = 'P';
//         line2[line2.size() - 1] = 'C';
//         DEBUG_VARSHOW2(reqQryDebugLog(),"path of put ,path of call",line1,line2);

//         _instrument_leg1 = createNewInstrument(line1, true);
//         _instrument_leg2 = createNewInstrument(line2, true);
//         UNSIGNED_LONG num1=_instrument_leg1->getSymbolId();
//         UNSIGNED_LONG num2=_instrument_leg2->getSymbolId();


//         DEBUG_VARSHOW(reqQryDebugLog(),"symbol id for 1",num1);
//         DEBUG_VARSHOW(reqQryDebugLog(),"symbol id for 2",num2);


//         _mkdata_leg1 = reqQryUpdateMarketData(_instrument_leg1->getSymbolId());
//         _mkdata_leg2 = reqQryUpdateMarketData(_instrument_leg2->getSymbolId());
//         // SIGNED_LONG putp=_mkdata_leg1->getBidPrice(0);
//         // SIGNED_LONG callp=_mkdata_leg2->getBidPrice(0);
        
//         //  DEBUG_VARSHOW(reqQryDebugLog(),"put bid",putp);
//         // DEBUG_VARSHOW(reqQryDebugLog(),"call bid",callp);

//         double put_price = _mkdata_leg1->getLastTradePrice() ;
//         double call_price = _mkdata_leg2->getLastTradePrice() ;
        
//         put_price/=100;
//         call_price/=100;

//         DEBUG_VARSHOW(reqQryDebugLog(),"put price",put_price);
//         DEBUG_VARSHOW(reqQryDebugLog(),"callPrice",call_price);
        
       


//         DEBUG_VARSHOW(reqQryDebugLog(),"strike",strike);
//         underlying_price = call_price - put_price + strike;
//         DEBUG_VARSHOW(reqQryDebugLog(),"underlyingPrice",underlying_price);
//         return underlying_price;
//     } catch (const std::exception &e) {
//         std::cerr << "Exception in get_underlying_price: " << e.what() << "\n";
//         DEBUG_MESSAGE(reqQryDebugLog(), "Exception in get_underlying_price");
//         terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
//         return -1;
//     }
// }
SIGNED_LONG SBA::Bidding::get_future_price(std::string name, std::string expiry) {
    try {
        SIGNED_LONG future_price = 0;
        const std::string dir_path = "/home/utrade/Utrade/algo_utilities/InstrumentList/";

        // ── Open directory using POSIX dirent ──────────────────────────────
        DIR *dir = opendir(dir_path.c_str());
        if (!dir) {
            std::cerr << "Not a valid directory: " << dir_path << "\n";
            DEBUG_MESSAGE(reqQryDebugLog(), "Nearest Future file not found");
            terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
            return -1;
        }

        std::string nearest_future_path = "";
        std::string min_date = "99999999";

        struct dirent *entry;
        while ((entry = readdir(dir)) != nullptr) {

            // ── Skip non-regular files ─────────────────────────────────────
            std::string fname = entry->d_name;
            if (fname == "." || fname == "..") continue;

            std::string full_path = dir_path + fname;

            struct stat st;
            if (stat(full_path.c_str(), &st) != 0) continue;
            if (!S_ISREG(st.st_mode)) continue;       // must be a regular file

            // ── Replicate original filename parsing logic ──────────────────
            auto dotpos = fname.rfind('.');
            std::string base = (dotpos == std::string::npos ? fname : fname.substr(0, dotpos));

            size_t idx1 = base.find('_');
            if (idx1 == std::string::npos || idx1 < 7) continue;

            base = base.substr(0, idx1);
            std::string symbol_name = base.substr(0, idx1 - 7);
            std::string expiry_date = convert_expiry_to_name(base.substr(idx1 - 7));

            if (name == symbol_name) {
                if (expiry_date >= expiry && expiry_date < min_date) {
                    min_date = expiry_date;
                    nearest_future_path = full_path;
                    DEBUG_VARSHOW(reqQryDebugLog(), "future_file", nearest_future_path);
                }
            }
        }
        closedir(dir);

        // ── Open the nearest future file ───────────────────────────────────
        if (nearest_future_path.empty()) {
            std::cerr << "No matching future file found for: " << name << "\n";
            DEBUG_MESSAGE(reqQryDebugLog(), "Nearest Future file not found");
            terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
            return -1;
        }

        std::ifstream infile(nearest_future_path);
        if (!infile) {
            std::cerr << "Could not open file: " << nearest_future_path << "\n";
            DEBUG_MESSAGE(reqQryDebugLog(), "Nearest Future file not found");
            terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
            return -1;
        }

        std::string line;
        if (std::getline(infile, line)) {
            std::string s = line;

            // ── Trim trailing whitespace ───────────────────────────────────
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
                s.pop_back();

            API2::COMMON::Instrument *_instrumentleg = createNewInstrument(s, true);

            DEBUG_MESSAGE(reqQryDebugLog(), "Instrument Found");
            API2::COMMON::MktData *_mkdataleg = reqQryUpdateMarketData(_instrumentleg->getSymbolId());
            DEBUG_VARSHOW(reqQryDebugLog(), "symbol id", _instrumentleg->getSymbolId());
            DEBUG_MESSAGE(reqQryDebugLog(), "Market Data Found");

            future_price = _mkdataleg->getLastTradePrice();
            SIGNED_LONG fut_bid_price = _mkdataleg->getBidPrice(0);
            SIGNED_LONG fut_ask_price = _mkdataleg->getAskPrice(0);

            DEBUG_VARSHOW(reqQryDebugLog(), "Future Price",    future_price);
            DEBUG_VARSHOW(reqQryDebugLog(), "Future Ask Price", fut_ask_price);
            DEBUG_VARSHOW(reqQryDebugLog(), "Future Bid Price", fut_bid_price);
        }

        return future_price;

    } catch (const std::exception &e) {
        std::cerr << "Exception in get_future_price: " << e.what() << "\n";
        DEBUG_MESSAGE(reqQryDebugLog(), "Exception in get_future_price");
        terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
        return -1;
    }
}


double SBA::Bidding::get_underlying_price(std::string name, std::string expiry) {
    try {
        SIGNED_LONG future_price = get_future_price(name, expiry);
        std::string exp_name = convert_exp_name(expiry);

        std::string str      = name + exp_name + ".txt";
        std::string filepath = "/home/utrade/Utrade/algo_utilities/InstrumentList/" + str;

        DEBUG_VARSHOW2(reqQryDebugLog(), "1 future price 2 exp name", future_price, exp_name);

        // ── Open the underlying file ───────────────────────────────────────
        std::ifstream infile(filepath);
        if (!infile) {
            DEBUG_MESSAGE(reqQryDebugLog(), "Underlying file not found");
            terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
            return -1;
        }

        std::string  result = "";
        SIGNED_LONG  mn     = 1e9;
        double       strike = -1;

        std::string line;
        while (std::getline(infile, line)) {
            std::istringstream iss(line);
            std::vector<std::string> words;
            std::string w;
            while (iss >> w)
                words.push_back(w);

            if (words.size() < 2) continue;

            SIGNED_LONG strike_price = std::stoll(words[words.size() - 2]);
            SIGNED_LONG diff         = std::abs(future_price - strike_price);

            if (diff < mn) {
                mn     = diff;
                result = line;
                strike = strike_price / 100.0;
            }
        }

        // ── Trim trailing whitespace ───────────────────────────────────────
        while (!result.empty() && std::isspace(static_cast<unsigned char>(result.back())))
            result.pop_back();

        std::string line1 = result;
        std::string line2 = result;
        line1[line1.size() - 1] = 'P';
        line2[line2.size() - 1] = 'C';

        DEBUG_VARSHOW2(reqQryDebugLog(), "path of put, path of call", line1, line2);

        _instrument_leg1 = createNewInstrument(line1, true);
        _instrument_leg2 = createNewInstrument(line2, true);

        UNSIGNED_LONG num1 = _instrument_leg1->getSymbolId();
        UNSIGNED_LONG num2 = _instrument_leg2->getSymbolId();

        DEBUG_VARSHOW(reqQryDebugLog(), "symbol id for 1", num1);
        DEBUG_VARSHOW(reqQryDebugLog(), "symbol id for 2", num2);

        _mkdata_leg1 = reqQryUpdateMarketData(_instrument_leg1->getSymbolId());
        _mkdata_leg2 = reqQryUpdateMarketData(_instrument_leg2->getSymbolId());

        double put_price  = _mkdata_leg1->getLastTradePrice();
        double call_price = _mkdata_leg2->getLastTradePrice();

        put_price  /= 100;
        call_price /= 100;

        DEBUG_VARSHOW(reqQryDebugLog(), "put price",  put_price);
        DEBUG_VARSHOW(reqQryDebugLog(), "callPrice",  call_price);
        DEBUG_VARSHOW(reqQryDebugLog(), "strike",     strike);

        double underlying_price = call_price - put_price + strike;
        DEBUG_VARSHOW(reqQryDebugLog(), "underlyingPrice", underlying_price);

        return underlying_price;

    } catch (const std::exception &e) {
        std::cerr << "Exception in get_underlying_price: " << e.what() << "\n";
        DEBUG_MESSAGE(reqQryDebugLog(), "Exception in get_underlying_price");
        terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
        return -1;
    }
}

void SBA::Bidding::calculate_greeks() {
    try {
        // portfolio_ask/bid/ltp() return paisa; displayed values are in lakhs of rupees.
        _params.ask = portfolio_ask() / 1e5;
        _params.bid = portfolio_bid() / 1e5;
        _params.ltp = portfolio_ltp() / 1e5;
        _params.totqty=portfolio_qty();
        _params.mtm=portfolio_MTM()/1e5;
        std::pair<SIGNED_LONG,SIGNED_LONG>atmStrike = atmstrike();
        if(_params.AtmToggle){
          _params.HedgeStrike=atmStrike.first;
        }
        else{
          _params.HedgeStrike=_params.Strike;
        }
        double delta = 0, gamma = 0, theta = 0, vega = 0;
        int sz=mp.size();
        for (int i = 0; i < sz; i++) {
            bool flag = true;
            double temp_delta = 0, temp_gamma = 0, temp_theta = 0, temp_vega = 0;

            if (mp[i]->option_type == "PE") flag = false;

            if (mp[i]->option_type != "XX") {
                double underlying_price = 0;
                double strike = mp[i]->strike;
                strike/=100;
                std::string key = mp[i]->name + mp[i]->expiry;

                if (futures_price.find(key) == futures_price.end()) {
                    underlying_price = get_underlying_price(mp[i]->name, mp[i]->expiry);
                    futures_price[key] = underlying_price;
                } else {
                    underlying_price = futures_price[key];
                }
                DEBUG_VARSHOW(reqQryDebugLog(),"Underlying Price",underlying_price);
                DEBUG_VARSHOW(reqQryDebugLog(),"Strike",strike);

                // DEBUG_VARSHOW(reqQryDebugLog(),"Calculate Greeks Function",MarketData[i]->getLastTradePrice());

                double midPrice=(MarketData[i]->getAskPrice(0)+MarketData[i]->getBidPrice(0))/2.0;
                midPrice/=100;
                DEBUG_VARSHOW(reqQryDebugLog(),"MidPrice",midPrice);

                DEBUG_VARSHOW(reqQryDebugLog(),"expiry",mp[i]->expiry);
                double time_to_expiry = GreeksCalc::getTTM(mp[i]->expiry);
                double implied_vol = GreeksCalc::impliedVolatility(
                    underlying_price,
                    strike,
                    time_to_expiry,
                    0,
                    midPrice,
                    flag
                );
                // if(std::isnan(implied_vol)||(!std::isfinite(implied_vol))){
                //   implied_vol=_params.ref_iv;
                // }
                
                if(_params.ref_iv){
                  implied_vol=_params.ref_iv;
                }
                DEBUG_VARSHOW2(reqQryDebugLog(),"time_to_expiry and implied vol",time_to_expiry,implied_vol);



                temp_delta = GreeksCalc::delta(underlying_price, strike, time_to_expiry, 0, implied_vol, flag);
                temp_gamma = GreeksCalc::gamma(underlying_price, strike, time_to_expiry, 0, implied_vol);
                temp_vega = GreeksCalc::vega(underlying_price, strike, time_to_expiry, 0, implied_vol);
                temp_theta = GreeksCalc::theta(underlying_price, strike, time_to_expiry, 0, implied_vol, flag);
                
                DEBUG_VARSHOW(reqQryDebugLog(),"delta",temp_delta);
                DEBUG_VARSHOW(reqQryDebugLog(),"gamma",temp_gamma);
                DEBUG_VARSHOW(reqQryDebugLog(),"theta",temp_theta);
                DEBUG_VARSHOW(reqQryDebugLog(),"vega",temp_vega);
                

            }
            else temp_delta=1;

            // if (mp[i]->position < 0) {
            //     temp_delta = -temp_delta;
            //     temp_theta = -temp_theta;
            //     temp_vega = -temp_vega;
            //     temp_gamma = -temp_gamma;
            // }

            delta += temp_delta*mp[i]->position;
            gamma += temp_gamma*mp[i]->position;
            theta += temp_theta*mp[i]->position;
            vega += temp_vega*mp[i]->position;
        }
        
        _params.delta = delta;
        _params.theta = theta;
        _params.gamma = (gamma);
        _params.vega = vega;
        _params.points=(_params.delta)/std::abs(_params.gamma);
        // DEBUG_VARSHOW(reqQryDebugLog(),"delta",_params.delta);
        // DEBUG_VARSHOW(reqQryDebugLog(),"gamma",_params.gamma);
        // DEBUG_VARSHOW(reqQryDebugLog(),"theta",_params.vega);
        // DEBUG_VARSHOW(reqQryDebugLog(),"vega",_params.theta);
        // DEBUG_VARSHOW2(reqQryDebugLog(),"time_to_expiry and implied vol",time_to_expiry,implied_vol);
        
        display_greeks();  // Optional
    } catch (const std::exception &e) {
        std::cerr << "Exception in calculate_greeks: " << e.what() << "\n";
        // DEBUG_MESSAGE(reqQryDebugLog(), "Exception in calculate_greeks");
        // terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
    }
}

std::string SBA::Bidding::get_min_expiry_date(){
  int sz=mp.size();
  std::string str="";
  if(sz) str=mp[0]->expiry;
  for(int i=0;i<sz;i++){
    str=min(mp[i]->expiry,str);
  }
  return str;
}

bool SBA::Bidding::is_points_valid(){
  // bool isBuy=false;
  double points;
  // double diff=abs(_params.down_hedge_point<_params.up_hedge_point);
  // if(diff<mp[0]->lot_size){
  //   return true;
  // }
  // DEBUG_VARSHOW(reqQryDebugLog(),"Points in",points_in);
  double points_in=0;
  if(_params.gamma==0){
    points=0;
    points_in=0;
  }
  else{
    points=_params.delta/std::abs(_params.gamma);
    points_in=mp[0]->lot_size/std::abs(_params.gamma);
  }
  DEBUG_VARSHOW(reqQryDebugLog(),"Points in",points_in);
  // double points_to_hedge=-1;
  // DEBUG_VARSHOW(reqQryDebugLog(),"uphedge",_params.up_hedge_point);
  // DEBUG_VARSHOW(reqQryDebugLog(),"downhedge",_params.down_hedge_point);
  // DEBUG_VARSHOW(reqQryDebugLog(),"Points in real",points);
  if(points_in>0){
    if(points>_params.down_hedge_point&&(points-points_in>_params.up_hedge_point)){
    // points_to_hedge=points-_params.up_hedge_point;
      return false;
    }
    if(points<_params.up_hedge_point&&((_params.down_hedge_point>points_in+points))){
      // points_to_hedge=_params.down_hedge_point-points;
      return false;
    }
  }
  else{
    if(points>_params.down_hedge_point&&(points+points_in>_params.up_hedge_point)){
    // points_to_hedge=points-_params.up_hedge_point;
      return false;
    }
    if(points<_params.up_hedge_point&&((_params.down_hedge_point>(-points_in)+points))){
      // points_to_hedge=_params.down_hedge_point-points;
      return false;
    }
  }

  // if(points>_params.up_hedge_point&&(_params.up_hedge_point-points_in>_params.down_hedge_point)){
  //   // points_to_hedge=points-_params.up_hedge_point;
  //   return false;
  // }
  // if(points<_params.down_hedge_point&&((_params.up_hedge_point>points_in+_params.down_hedge_point))){
  //   // points_to_hedge=_params.down_hedge_point-points;
  //   return false;
  // }
  return true;
}

void SBA::Bidding::create_option_chain(){

    try{
      std::string str="/home/utrade/Utrade/algo_utilities/ConfigList/";
      if(mp.size()) str+=mp[0]->name;
      else str+="";
      str+=".txt";
      std::ifstream file(str);
      
      if (!file.is_open()) {
          std::cerr << "Error opening file!" << std::endl;
          DEBUG_MESSAGE(reqQryDebugLog(), "Instrument list not found");
          // terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
          onCMDTerminateStartegy();
          return ;
      }
      char ch;
      std::string trader_id,unerlying,expiry;
      std::vector<SIGNED_LONG>s;
      std::string st=""; 
      while(file.get(ch)){
          if(ch==','){
              if(st.size()) s.push_back(std::stoll(st));
              st="";
          }
          else if(ch=='\n'){
              if(st.size()) s.push_back(std::stoll(st));
              st="";
          }
          else st+=ch; 
      }
      if(st.size()) s.push_back(std::stoll(st));
      file.close();
      for(int i=40;i>=-20;i--){        
          long int val = s[0]-s[1]*i;
          // DEBUG_VARSHOW(reqQryDebugLog(),"strike ",val);
          opt_chain.push_back(val);
      }
  }
   catch (const std::exception &e) {
        std::cerr << "Exception in calculate_greeks: " << e.what() << "\n";
        DEBUG_MESSAGE(reqQryDebugLog(), "Exception in Instrument List");
        terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
    }
}

void SBA::Bidding::add_strike(SIGNED_LONG strike,std::string expiry,std::string option_type){
  
  inst_params *temp=new inst_params;
  temp->strike=strike;
  temp->expiry=expiry;
  temp->option_type=option_type;
  temp->lot_size=mp[0]->lot_size;
  temp->position=0;
  temp->name=mp[0]->name;
  temp->price=-1;
  
  int sz=mp.size();
  mp[sz]=temp;
  std::string s="DEFAULT NSEFO "+temp->name+" " +temp->expiry+" "+std::to_string(temp->strike)+" "+temp->option_type[0];
  // DEBUG_VARSHOW(reqQryDebugLog(),"string s put ",s);
  strike_match[std::to_string(temp->strike)+temp->expiry+temp->option_type]=sz;
  Instrument[sz]=createNewInstrument(s,true);
    // mp[sz]->lot_size=Instrument[i]->getStaticData()->marketLot;
  MarketData[sz]=reqQryUpdateMarketData(Instrument[sz]->getSymbolId());
  temp->price=MarketData[sz]->getClosePrice();
  
  Position[sz]=temp->position;
  API2::COMMON::OrderWrapper longOrder = API2::COMMON::OrderWrapperAPI(
                                                        Instrument[sz],
                                                        API2::CONSTANTS::CMD_OrderMode_BUY,
                                                        this,
                                                        _params.account
                                                        );
  API2::COMMON::OrderWrapper shortOrder = API2::COMMON::OrderWrapperAPI(
                                                        Instrument[sz],
                                                        API2::CONSTANTS::CMD_OrderMode_SELL,
                                                        this,
                                                        _params.account
                                                        );

  OrderWrapper[sz]=std::make_pair(longOrder,shortOrder);
  return;
}

std::pair<SIGNED_LONG ,SIGNED_LONG> SBA::Bidding::atmstrike(){

  double spot_price = get_underlying_price(mp[0]->name,forward_expiry);
  spot_price*=100;
  SIGNED_LONG spot=spot_price;
  SIGNED_LONG diff=1e9;
  SIGNED_LONG atm_strike=-1;
  int sz=opt_chain.size();
  for(int i=0;i<sz;i++){
    SIGNED_LONG df=abs(opt_chain[i]-spot);
    if(df<diff){
      atm_strike=opt_chain[i];
      diff=df;
    }
  }

  return {atm_strike,spot};
}

void SBA::Bidding::forwardHedging(){
  
  double points=0;
  if(_params.gamma==0){
    points=0;
  }
  else points=_params.delta/std::abs(_params.gamma);

  DEBUG_MESSAGE(reqQryDebugLog(),"Inside Forward Hedging");
  DEBUG_VARSHOW(reqQryDebugLog(),"UpHedgePoints",_params.up_hedge_point);
  DEBUG_VARSHOW(reqQryDebugLog(),"downHedgePoints",_params.down_hedge_point);
  DEBUG_VARSHOW(reqQryDebugLog(),"Actual Points",points);
  // DEBUG_VARSHOW(reqQryDebugLog(),"Delta",_params.delta);
  // DEBUG_VARSHOW(reqQryDebugLog(),"Gamma",_params.gamma);

  

  double points_to_hedge=-1;
  std::pair<SIGNED_LONG,SIGNED_LONG>p=atmstrike();
  // std::pair<SIGNED_LONG,SIGNED_LONG>p={5800000,0};

  SIGNED_LONG atm_strike=p.first;
  SIGNED_LONG spot_price=p.second;
  if(!_params.AtmToggle) atm_strike = _params.Strike*100;

  DEBUG_VARSHOW(reqQryDebugLog(),"ATM Strike to Hedge",atm_strike);
  

  std::string putstr="DEFAULT NSEFO "+mp[0]->name+" "+forward_expiry+" "+std::to_string(atm_strike)+" P";
  std::string callstr="DEFAULT NSEFO "+mp[0]->name+" "+forward_expiry+" "+std::to_string(atm_strike)+" C"; 

  // DEBUG_VARSHOW(reqQryDebugLog(),"Put String",putstr);
  // DEBUG_VARSHOW(reqQryDebugLog(),"Put String",callstr)


  
  // API2::COMMON::Instrument *putinst = createNewInstrument(putstr, true);
  // API2::COMMON::Instrument *callinst = createNewInstrument(callstr, true);

  // API2::COMMON::MktData *putmktData = reqQryUpdateMarketData(putinst->getSymbolId());
  // API2::COMMON::MktData *callmktData = reqQryUpdateMarketData(callinst->getSymbolId());
    API2::COMMON::Instrument *putinst = nullptr;
  API2::COMMON::Instrument *callinst = nullptr;
  API2::COMMON::MktData *putmktData = nullptr;
  API2::COMMON::MktData *callmktData = nullptr;
  
  try {
    putinst = createNewInstrument(putstr, true);
    DEBUG_MESSAGE(reqQryDebugLog(), "Put instrument created successfully");
  } catch (const std::exception &e) {
    DEBUG_MESSAGE(reqQryDebugLog(), "Exception while creating put instrument: " );
    return; // exit early, cannot proceed without instrument
  } catch (...) {
    DEBUG_MESSAGE(reqQryDebugLog(), "Unknown exception while creating put instrument");
    return;
  }

  try {
    callinst = createNewInstrument(callstr, true);
    DEBUG_MESSAGE(reqQryDebugLog(), "Call instrument created successfully");
  } catch (const std::exception &e) {
    DEBUG_MESSAGE(reqQryDebugLog(), "Exception while creating call instrument: " );
    return;
  } catch (...) {
    DEBUG_MESSAGE(reqQryDebugLog(), "Unknown exception while creating call instrument");
    return;
  }

  // ===== TRY 2: Fetch Market Data =====
  try {
    putmktData = reqQryUpdateMarketData(putinst->getSymbolId());
    DEBUG_MESSAGE(reqQryDebugLog(), "Put market data fetched successfully");
  } catch (const std::exception &e) {
    DEBUG_MESSAGE(reqQryDebugLog(), "Exception while fetching put market data: " );
    return;
  } catch (...) {
    DEBUG_MESSAGE(reqQryDebugLog(), "Unknown exception while fetching put market data");
    return;
  }

  try {
    callmktData = reqQryUpdateMarketData(callinst->getSymbolId());
    DEBUG_MESSAGE(reqQryDebugLog(), "Call market data fetched successfully");
  } catch (const std::exception &e) {
    DEBUG_MESSAGE(reqQryDebugLog(), "Exception while fetching call market data: " );
    return;
  } catch (...) {
    DEBUG_MESSAGE(reqQryDebugLog(), "Unknown exception while fetching call market data");
    return;
  }

  std::string ce_match = std::to_string(atm_strike) + forward_expiry + "CE";
  std::string pe_match = std::to_string(atm_strike) + forward_expiry + "PE";
  
  
  
  bool isBuy=true;

  if(points>_params.down_hedge_point){
  

    points_to_hedge=((_params.down_hedge_point-_params.down_po_change)-points)*std::abs(_params.gamma);
  }
  else if(points<_params.up_hedge_point){
    
    points_to_hedge=((_params.up_hedge_point+_params.up_po_change)-points)*std::abs(_params.gamma);
    // isBuy=true;
  }
  

  
  if(points_to_hedge<0){
    isBuy=false;
    points_to_hedge=abs(points_to_hedge);
  }

  double ltsz=mp[0]->lot_size;
  if(ltsz==0) ltsz=1;
  double lts = (points_to_hedge)/ltsz;
  SIGNED_LONG lots=(lts);
  DEBUG_VARSHOW(reqQryDebugLog(),"points to hedge",points_to_hedge);

  DEBUG_VARSHOW(reqQryDebugLog(),"Lots to trade",lots);

  if(lots==0){
    hedgingToggle = false;
    return;
  }
  else{
    hedgingToggle = true;
  }
  // std::string ce_match=std::to_string(atm_strike)+forward_expiry+"CE";
  // std::string pe_match=std::to_string(atm_strike)+forward_expiry+"PE";

  //  if(callPrice==0||putPrice==0){
  //     DEBUG_MESSAGE(reqQryDebugLog(),"Price Not available");
  //     return;
  // }
   

  // if(strike_match.find(pe_match)==strike_match.end()){
  //   add_strike(atm_strike,forward_expiry,"PE");
    
  // }

  // if(strike_match.find(ce_match)==strike_match.end()){
  //   add_strike(atm_strike,forward_expiry,"CE");
    
  // }

  API2::COMMON::OrderWrapper longOrder = API2::COMMON::OrderWrapperAPI(
                                                          this,
                                                          callinst,
                                                          API2::CONSTANTS::CMD_OrderMode_BUY,
                                                          _params.account,
                                                          putinst,
                                                          API2::CONSTANTS::CMD_OrderMode_SELL,
                                                          _params.account
                                                          );
  API2::COMMON::OrderWrapper shortOrder = API2::COMMON::OrderWrapperAPI(
                                                          this,
                                                          callinst,
                                                          API2::CONSTANTS::CMD_OrderMode_SELL,
                                                          _params.account,
                                                          putinst,
                                                          API2::CONSTANTS::CMD_OrderMode_BUY,
                                                          _params.account
                                                         );

  std::pair<API2::COMMON::OrderWrapper,API2::COMMON::OrderWrapper>fwdOrderWrap={longOrder,shortOrder};
  
  forward_hedging_container.clear();
  DEBUG_MESSAGE(reqQryDebugLog(),"Order Place Problem");

  if(isBuy){
    
    SIGNED_LONG callPrice=callmktData->getAskPrice(0);
    SIGNED_LONG putPrice=putmktData->getBidPrice(0);
    SIGNED_LONG callPrice1=callmktData->getBidPrice(0);
    SIGNED_LONG putPrice1=putmktData->getAskPrice(0);

    if(callPrice==0||putPrice==0||callPrice1==0||putPrice1==0){
      DEBUG_MESSAGE(reqQryDebugLog(),"Price Not available in forward Hedging");
      return;
    }

    SIGNED_LONG qty=std::min(lots,_params.singleOrderLimit)*ltsz;
    DEBUG_VARSHOW(reqQryDebugLog(),"qty to hedge long forward",qty);
    // fwdOrderWrap.first.cancelOrder(_riskStatus);
    // forward_hedging_container[fwdOrderWrap.first.getLeg1OrderId()]={strike_match[ce_match],1};
    // forward_hedging_container[fwdOrderWrap.first.getLeg2OrderId()]={strike_match[pe_match],0};
    
    forward_hedging_container[fwdOrderWrap.first.getLeg1OrderId()]={ce_match,1};
    forward_hedging_container[fwdOrderWrap.first.getLeg2OrderId()]={pe_match,0};

    fwdOrderWrap.first.newOrder(_riskStatus,callPrice,qty,putPrice,qty);
    

    

  }
  else{

    SIGNED_LONG callPrice=callmktData->getBidPrice(0);
    SIGNED_LONG putPrice=putmktData->getAskPrice(0);
    
    SIGNED_LONG callPrice1=callmktData->getAskPrice(0);
    SIGNED_LONG putPrice1=putmktData->getBidPrice(0);

    if(callPrice==0||putPrice==0||callPrice1==0||putPrice1==0){
      DEBUG_MESSAGE(reqQryDebugLog(),"Price Not available in forward Hedging");
      return;
    }
    SIGNED_LONG qty=std::min(lots,_params.singleOrderLimit)*ltsz;
    DEBUG_VARSHOW(reqQryDebugLog(),"qty to hedge short forward",qty);
    // fwdOrderWrap.second.cancelOrder(_riskStatus);
    // forward_hedging_container[fwdOrderWrap.second.getLeg1OrderId()]={strike_match[ce_match],0};
    // forward_hedging_container[fwdOrderWrap.second.getLeg2OrderId()]={strike_match[pe_match],1};

    
    forward_hedging_container[fwdOrderWrap.second.getLeg1OrderId()]={ce_match,0};
    forward_hedging_container[fwdOrderWrap.second.getLeg2OrderId()]={pe_match,1};

    fwdOrderWrap.second.newOrder(_riskStatus,callPrice,qty,putPrice,qty);
    
  }
  

}

void SBA::Bidding::createOrderIds()
{
  
}




void SBA::Bidding::registerSymbols()
{

  // init_exp_und();
  // onCMDTerminateStartegy();
  // Init_position_var();

  // readPosition();
  temp_instrument=createNewInstrument(_params.symbolLeg_1,true,false,true);
  read_portfolio_csv();
  create_Instruments();
  create_option_chain();
  forward_expiry=get_min_expiry_date();
  onDefaultEventRan=false;
  if(forward_expiry.size()==0){
    DEBUG_MESSAGE(reqQryDebugLog(),"No expiry found for the underlying");
    onCMDTerminateStartegy();
    return;
  }
  // if(_params.up_hedge_point<_params.down_hedge_point){
  //   DEBUG_MESSAGE(reqQryDebugLog(),"Up Hedge and Down hedge not correct");
  //   terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
  // }
  DEBUG_VARSHOW(reqQryDebugLog(),"Forward Expiry",forward_expiry);
  bool checkValidation = validateParameters();
  if(checkValidation==false){
    DEBUG_MESSAGE(reqQryDebugLog(),"Parameter Validation Failed");
    onCMDTerminateStartegy();
    return;
  }

  // createOrderIds();
  
  // onCMDTerminateStartegy();

  return;

}

bool SBA::Bidding::validateParameters()
{
  
  DEBUG_MESSAGE(reqQryDebugLog(),"In Validate Parameters");
  double underlyingPrice = get_underlying_price(mp[0]->name,forward_expiry);
  if(!_params.AtmToggle&&_params.forward_hedge){
    double diff = std::abs(underlyingPrice-_params.Strike);
    double deviaton = (diff/underlyingPrice)*100;
    if(deviaton>deviationThreshold){
      DEBUG_VARSHOW(reqQryDebugLog(),"Deviation of the Hedge Strike you selected is greater than deviation threshold",deviationThreshold);
      return false;
    }
    if(!is_valid_strike(mp[0]->name,mp[0]->expiry,_params.Strike*100)){
      DEBUG_MESSAGE(reqQryDebugLog(),"Hedge strike is not valid");
      return false;
    }
  }
  return true;
  


}



void SBA::Bidding::init_exp_und(){
  API2::COMMON::Instrument * Temp_instrument = createNewInstrument(_params.symbolLeg_1,true,false,true);
  // API2::COMMON::SymbolStaticData * ptr =  Temp_instrument->getStaticData();

  _instrument_leg1=Temp_instrument;

  
  
  if (Temp_instrument)
  { 
    SIGNED_LONG mk_lot=Temp_instrument->getStaticData()->marketLot;
    DEBUG_VARSHOW(reqQryDebugLog(),"lot size",mk_lot);
    ticksize=Temp_instrument->getStaticData()->tickSize;
    expYear= Temp_instrument->getStaticData()->maturityYearmon;
    expDay= Temp_instrument->getStaticData()->maturityDay;  

    std::string scripname = Temp_instrument->getStaticData()->scripName;
    std::istringstream iss(scripname);
    std::vector<std::string> words;
    std::string word;


    while (iss >> word) {   // operator>> skips spaces automatically
        words.push_back(word);
    }
    
    underlying=words[0];

    int n=words[1].size();
    
    DEBUG_VARSHOW(reqQryDebugLog(),"Instrument Expiry Day",expDay);
    DEBUG_VARSHOW(reqQryDebugLog(),"instrument Expiry Year",expYear);

    expiryDate=std::to_string(expYear);
    std::string s=std::to_string(expDay);
    if(s.size()==1) s="0"+s;
    expiryDate+=s;
    DEBUG_VARSHOW(reqQryDebugLog(),"instrument Expiry wholeDate",expiryDate);

    expiry = words[1].substr(0,n-2);

    // DEBUG_VARSHOW(reqQryDebugLog(),"raw time",rawTime);
    // DEBUG_VARSHOW(reqQryDebugLog(),"expiry date of contract",epoch_time);
    DEBUG_VARSHOW(reqQryDebugLog(),"Instrument Expiry Symbol",expiry);
    DEBUG_VARSHOW(reqQryDebugLog(),"instrument name of contract",underlying);
    DEBUG_VARSHOW(reqQryDebugLog(),"instrument scripname",scripname);
    DEBUG_VARSHOW(reqQryDebugLog(),"instrument ExpDate",expDate);




  }else{
    DEBUG_MESSAGE(reqQryDebugLog(),"Some thing wrong with instrument");
  }

}


void SBA::Bidding::init_start_time(){
  start_time=std::chrono::high_resolution_clock::now();
}
void SBA::Bidding::onTimerEvent()
{
  if (_terminateCheck)
    return;
  reqTimerEvent(100000);
  std::chrono::steady_clock::time_point currentTime = std::chrono::steady_clock::now();

  if(pauseTime>currentTime) {
    DEBUG_MESSAGE(reqQryDebugLog(),"Paused Due to RMS Rejection");
    return;
  }
  
  if(_modify)
  {
    mapModifiedParameters();
    _modify =false;
  }
  end_time=std::chrono::high_resolution_clock::now();
  SIGNED_LONG elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time).count();
  calculate_greeks();
  if( check())
  {
    DEBUG_MESSAGE( reqQryDebugLog(), "strategy executed successfully");
    onCMDTerminateStartegy();
    
    return;
  }
  // if(_modify)
  // {
  //   mapModifiedParameters();
  //   _modify =false;
  // }
  if(elapsed>200){
    clearIdentifier();
    init_start_time();
    counter=0;
    count=0;
  }

  if(!_params.run){
    if(_params.forward_hedge&&check_gamma_threshold()&&!is_points_valid()&&(hedgingToggle)){
      calculate_greeks();
      DEBUG_MESSAGE(reqQryDebugLog(),"Forward Hedging Start");
      forwardHedging();
    }
    return;
  }
  
  onDefaultEventRan=false;
  if(!stop_condition()){
    DEBUG_MESSAGE(reqQryDebugLog(),"Threshold Greater than ask");
  }
  else if(!flag_price_found){
    DEBUG_MESSAGE(reqQryDebugLog(),"Price is empty");
  }
  else if(!check_onDefault_status()){
    // Orders from a previous onDefaultEvent() call are still unconfirmed
    // (counter != count). Treat this the same as "default path is active" so
    // the hedge check below doesn't fire into in-flight orders.
    DEBUG_MESSAGE(reqQryDebugLog(),"All Orders are not squared off");
    onDefaultEventRan=true;
  }
  else{
    DEBUG_MESSAGE(reqQryDebugLog(),"default event called");
    onDefaultEventRan=true;
    onDefaultEvent();
  }

  // onDefaultEvent() already handles hedging internally when it runs, so only
  // check hedging here when the default path is fully idle this tick — not
  // running AND no orders from it still pending confirmation.
  if(!onDefaultEventRan&&_params.forward_hedge&&check_gamma_threshold()&&!is_points_valid()&&(hedgingToggle)){
    calculate_greeks();
    DEBUG_MESSAGE(reqQryDebugLog(),"Forward Hedging Start");
    forwardHedging();
  }
}

void SBA::Bidding::bidDriver(void *params)
{
  API2::StrategyParameters *sgParams = (API2::StrategyParameters *)params;
  boost::shared_ptr<API2::SGContext> obj(new SBA::Bidding(sgParams));
  obj->reqStartAlgo(true, false);
  API2::SGContext::registerStrategy(obj);
  obj->reqTimerEvent(1000000);
}

bool SBA::Bidding::validateModParameters()
{
  if(_modParams.forward_hedge){
    if(_modParams.up_hedge_point>=_modParams.down_hedge_point){
      DEBUG_MESSAGE(reqQryDebugLog(),"Up Hedge and Down hedge not correct");
      return false;
    }
    double underlyingPrice = get_underlying_price(mp[0]->name,forward_expiry);
    double diff = std::abs(underlyingPrice-_modParams.Strike);
    double deviaton = (diff/underlyingPrice)*100;
    
    if((!_modParams.AtmToggle) &&deviaton>deviationThreshold){
      DEBUG_VARSHOW(reqQryDebugLog(),"Deviation of the Hedge Strike you selected is greater than deviation threshold",deviationThreshold);
      return false;
    }
    if(!is_valid_strike(mp[0]->name,mp[0]->expiry,_modParams.Strike*100)){
      DEBUG_MESSAGE(reqQryDebugLog(),"Hedge strike is not valid");
      return false;
    }
  }
  return true;
}


void SBA::Bidding::onCMDModifyStrategy(API2::AbstractUserParams *newParams)
{
  API2::UserParams *customParams = (API2::UserParams *)newParams;
  DEBUG_MESSAGE(reqQryDebugLog(), "Modifying strategy");
  if (!setInternalParameters(customParams, _modParams))
  {
    DEBUG_MESSAGE(reqQryDebugLog(), "Parameters are wrong from the frontend");
    dump(_modParams);
    // modifyStrategy();
    // reqAddStrategyError("Parameters are not Set correctly ");

    reqSendStrategyResponse(API2::CONSTANTS::RSP_ResponseType_STRATEGY_RUNNING,
                        API2::CONSTANTS::RSP_RiskStatus_SUCCESS,
                        API2::CONSTANTS::RSP_StrategyComment_MAX);

    // terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
    return;
  }
  if(!validateModParameters()) {
    _modify = false;
    DEBUG_MESSAGE(reqQryDebugLog(), "Modified Parameters are wrong from the frontend");
    dump(_modParams);
    reqSendStrategyResponse(API2::CONSTANTS::RSP_ResponseType_STRATEGY_RUNNING,
                        API2::CONSTANTS::RSP_RiskStatus_SUCCESS,
                        API2::CONSTANTS::RSP_StrategyComment_MAX);

    // terminateStrategyComment(API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
    return;
  }

  if (_terminateCheck)
    return;

  modifyStrategy();

  reqSendStrategyResponse(API2::CONSTANTS::RSP_ResponseType_STRATEGY_RUNNING,
                          API2::CONSTANTS::RSP_RiskStatus_SUCCESS,
                          API2::CONSTANTS::RSP_StrategyComment_USER_INPUT);
}

void SBA::Bidding::modifyStrategy()
{
  _modify = true;
  // onDefaultEvent();
  return;
}

void SBA::Bidding::onCMDTerminateStartegy()
{
  DEBUG_MESSAGE(reqQryDebugLog(), "Terminated from frontend");
  clearIdentifier();
  terminateStrategyComment(API2::CONSTANTS::
    RSP_StrategyComment_STRATEGY_COMPLETED_SUCCESSFULLY);
}
  
void SBA::Bidding::onDefaultEvent()
{
  counter=0;
  count=0;
  
  if( check())
  {
    DEBUG_MESSAGE( reqQryDebugLog(), "strategy executed successfully");
    onCMDTerminateStartegy();
    
    return;
  }
  else
  { 
    
    if(isPositionPresent()&&_params.run){
      // This position-state has been seen before -> squaring off directly
      // instead of hedging again so the position does not go in a loop.
      DEBUG_MESSAGE(reqQryDebugLog(),"Position already present, Squaring Off Start");
      placeOrder();
    }
    else if(!checkQtyLessThanThreshold()&&_params.forward_hedge&&check_gamma_threshold()&&!is_points_valid()&&(hedgingToggle)){
      calculate_greeks();
      DEBUG_MESSAGE(reqQryDebugLog(),"Forward Hedging Start");

      forwardHedging();
    }
    else if(_params.run){
      DEBUG_MESSAGE(reqQryDebugLog(),"Squaring Off Start");
      placeOrder();
    }
    // placeOrder();
  }
  return;
}
bool SBA::Bidding::checkQtyLessThanThreshold(){
  int lotSize = mp[0]->lot_size;
  for(auto &it:Position){
    if(abs(it.second)>(lotSize*20)) {
      return false;
    }
  }
  return true;
}
// Builds a deterministic key for the current position-state and checks the
// hashmap of previously seen positions. Returns true if this exact position
// was already seen; otherwise records it and returns false. Used so a
// recurring position is squared off instead of hedged again (no loop).
bool SBA::Bidding::isPositionPresent(){
  // std::map keeps the key order-independent of Position's hash ordering.
  std::map<SIGNED_LONG,SIGNED_LONG> ordered(Position.begin(),Position.end());
  std::string key;
  for(auto &it:ordered){
    key += std::to_string(it.first) + ":" + std::to_string(it.second) + ";";
  }
  if(prevPositionMap.find(key)!=prevPositionMap.end()){
    return true;
  }
  // Keep the map bounded: clear it once it grows past 100000 entries.
  if(prevPositionMap.size()>100000){
    prevPositionMap.clear();
  }
  prevPositionMap[key]=true;
  return false;
}
bool SBA::Bidding::check_onDefault_status(){
  if(counter==count) return true;
  return false;
}

double SBA::Bidding::portfolio_MTM(){
  double portfolio_MTM=fix_mtm,normalise_factor=abs(Position[0]);
  DEBUG_MESSAGE(reqQryDebugLog(),"Inside MTM Calculation");
  for(auto &it:Position){
    SIGNED_LONG price=0;
    DEBUG_VARSHOW2(reqQryDebugLog(),"strike and close price",mp[it.first]->strike,mp[it.first]->price);
    if(MarketData[it.first]->getAskPrice(0)==0||MarketData[it.first]->getBidPrice(0)==0){
      flag_price_found=false;
      return 1e7;
    }
    flag_price_found=true;
    SIGNED_LONG mid_price=(MarketData[it.first]->getAskPrice(0)+MarketData[it.first]->getBidPrice(0))/2;
    if(mp[it.first]->position>0) price=mid_price-mp[it.first]->price;
    else price=mp[it.first]->price-mid_price;

    portfolio_MTM+=(price*abs(mp[it.first]->position));
    DEBUG_VARSHOW2(reqQryDebugLog(),"Price and Qty MTM",price,abs(mp[it.first]->position));

  }

  return portfolio_MTM;
}

double SBA::Bidding::portfolio_bid(){
  double portfolio_bid=fix_mtm,normalise_factor=abs(Position[0]);
  DEBUG_MESSAGE(reqQryDebugLog(),"Inside Bid Calculation");
  for(auto &it:Position){
    SIGNED_LONG price=0;
    DEBUG_VARSHOW2(reqQryDebugLog(),"strike and close price",mp[it.first]->strike,mp[it.first]->price);
    if(MarketData[it.first]->getAskPrice(0)==0||MarketData[it.first]->getBidPrice(0)==0){
      flag_price_found=false;
      return 1e7;
    }
    if(mp[it.first]->position>0) price=MarketData[it.first]->getAskPrice(0)-mp[it.first]->price;
    else price=mp[it.first]->price-MarketData[it.first]->getBidPrice(0);
    // DEBUG_VARSHOW2(reqQryDebugLog(),"Price and Qty",price,abs(mp[it.first]->position));
    
    portfolio_bid+=(price*abs(mp[it.first]->position));
    DEBUG_VARSHOW2(reqQryDebugLog(),"Price and Qty Bid",price,abs(mp[it.first]->position));

  }

  return portfolio_bid;
}
double SBA::Bidding::portfolio_ask(){
  DEBUG_MESSAGE(reqQryDebugLog(),"Inside Ask Calculation");

  double portfolio_ask=fix_mtm,normalise_factor=abs(Position[0]);
  for(auto &it:Position){
    SIGNED_LONG price=0,close_price=0;
    DEBUG_VARSHOW2(reqQryDebugLog(),"strike and close price",mp[it.first]->strike,mp[it.first]->price);
    if(MarketData[it.first]->getAskPrice(0)==0||MarketData[it.first]->getBidPrice(0)==0){
      flag_price_found=false;
      return 1e7;
    }
    if(mp[it.first]->position>0) price=MarketData[it.first]->getBidPrice(0)-mp[it.first]->price;
    else price=mp[it.first]->price-MarketData[it.first]->getAskPrice(0);
    
    portfolio_ask+=(price*abs(mp[it.first]->position));
    DEBUG_VARSHOW2(reqQryDebugLog(),"Price and Qty Ask",price,abs(mp[it.first]->position));
  }
  return portfolio_ask;
}
double SBA::Bidding::portfolio_ltp(){
  double portfolio_ltp=fix_mtm,normalise_factor=abs(Position[0]);
  DEBUG_MESSAGE(reqQryDebugLog(),"Inside LTP Calculation");
  
  
  for(auto &it:Position){
    SIGNED_LONG price=0,close_price=0;
    if(mp[it.first]->position>0) price=MarketData[it.first]->getLastTradePrice()-mp[it.first]->price;
    else price=mp[it.first]->price-MarketData[it.first]->getLastTradePrice();
    portfolio_ltp+=(price*abs(mp[it.first]->position));
  }
 

  // if(price==0) price=1e9;
  return portfolio_ltp;
}

SIGNED_LONG SBA::Bidding::portfolio_qty(){
  SIGNED_LONG tot_qty=0;
  int sz=mp.size();
  for(int i=0;i<sz;i++){
    tot_qty+=abs(mp[i]->position);
  }
  return tot_qty;
}


bool SBA::Bidding::check_gamma_threshold() {

  DEBUG_VARSHOW2(reqQryDebugLog(),"Gamma and Gamma Threshold",_params.gamma,_params.gamma_threshold);
  if(std::abs(_params.gamma)>std::abs(_params.gamma_threshold)) {
    DEBUG_VARSHOW(reqQryDebugLog(),"GammaThreshold",true);
    return true;
  }
  
  DEBUG_VARSHOW(reqQryDebugLog(),"GammaThreshold",false);
  return false;
}

bool SBA::Bidding::stop_condition(){
  // double diff=portfolio_ask()-portfolio_bid();
  double ask=portfolio_ask();
  ask/=100;

  DEBUG_VARSHOW(reqQryDebugLog(),"threshold",abs(_params.threshold));
  if((ask)>(_params.threshold)) return true;
  return false;
}
void SBA::Bidding::placeOrder(){
  if(check()){
  
    DEBUG_MESSAGE(reqQryDebugLog(), "Strategy successfully terminated after trades: ");
    onCMDTerminateStartegy();
  }
  SIGNED_LONG mx=-1e9;
  mx=MaxCalc();  
  SIGNED_LONG mxQty=_params.singleOrderLimit;
  SIGNED_LONG mxLots=std::min(mx,mxQty);
  for(auto &it: OrderWrapper){

    SIGNED_LONG qty=mp[it.first]->position;
    // DEBUG_VARSHOW(reqQryDebugLog(),"qty",qty);
    
    SIGNED_LONG price=0;
    SIGNED_LONG lotSize=mp[it.first]->lot_size;
    SIGNED_LONG tot_lots=abs(qty/lotSize);

    if(qty<0){
      
      SIGNED_LONG qty_trade=std::min((mxLots*(tot_lots)+(mx/2))/mx,tot_lots);
      
      // price=PE_MarketData[it.first]->getBidPrice(1);
      auto* md = MarketData[it.first];
      
      
      if (md == nullptr) {
          DEBUG_MESSAGE(reqQryDebugLog(),"Error in marketdata");
          
          continue;
      }

      else{
        // price=std::min(md->getBidPrice(0)+ticksize*payups,md->getAskPrice(0));
        price = md->getAskPrice(0); 
         // safe call now
      }
      if(price==0) continue;

      
      DEBUG_VARSHOW(reqQryDebugLog(),"strike",mp[it.first]->strike);
      DEBUG_VARSHOW(reqQryDebugLog(),"Qty",qty_trade);
      DEBUG_VARSHOW(reqQryDebugLog(),"Price",price);
      DEBUG_VARSHOW(reqQryDebugLog(),"Net Position",qty);
      DEBUG_MESSAGE(reqQryDebugLog(),"Inside Call");

      it.second.first.cancelOrder(_riskStatus);
      it.second.first.reset();
      
      
      
      std::pair<API2::COMMON::OrderWrapper,SIGNED_LONG>p;
      p.first=it.second.first;
      p.second=it.first;
      OrderId_Container[it.second.first._orderId]=p;
      
      if(qty_trade){
        counter++;
        it.second.first.newOrder(_riskStatus,price,qty_trade*lotSize);
        init_start_time();
      }
        

   
    }
    else if(qty>0){
    
      // SIGNED_LONG qty_trade=std::min((mxLots*std::abs(tot_lots))/mx,std::abs(tot_lots));
      SIGNED_LONG qty_trade=std::min((mxLots*(tot_lots)+(mx/2))/mx,tot_lots);
      
      // price=PE_MarketData[it.first]->getAskPrice(-1);
      auto* md = MarketData[it.first];
      if (md == nullptr) {
          DEBUG_MESSAGE(reqQryDebugLog(),"Error in marketdata");  
          continue;
      }

      else{
        price = md->getBidPrice(0);  // safe call now
        // price=std::max(md->getAskPrice(0)-ticksize*payups,price);
      }

      if(price==0) continue;

      DEBUG_VARSHOW(reqQryDebugLog(),"strike",mp[it.first]->strike);
      DEBUG_VARSHOW(reqQryDebugLog(),"Qty",qty_trade);
      DEBUG_VARSHOW(reqQryDebugLog(),"Price",price);
      DEBUG_VARSHOW(reqQryDebugLog(),"Net Position",qty);

      it.second.second.cancelOrder(_riskStatus);
      it.second.second.reset();
      
      
      std::pair<API2::COMMON::OrderWrapper,SIGNED_LONG>p;
      p.first=it.second.second;
      p.second=it.first;
      OrderId_Container[it.second.second._orderId]=p;
      
      if(qty_trade){
        counter++;
        // DEBUG_MESSAGE(reqQryDebugLog(),"Inside Put");
        it.second.second.newOrder(_riskStatus,price,qty_trade*lotSize);
        init_start_time();
      }


    
      // DEBUG_MESSAGE(reqQryDebugLog(),"Order Placed");
    }
  }
}




void SBA::Bidding::terminateStrategyComment(API2::DATA_TYPES::StrategyComment comment)
{
  if (_terminateCheck) return;

  _terminateCheck = true;

  // Cancel every pending order FIRST, then snapshot the position — dumping
  // before cancellation could capture a position that's about to change from
  // an order that's still working.
  reqCancelAllOrders();

  // Snapshot the live position on every stop path (user stop, error, reject —
  // all route through here), guarded so an early failure before the portfolio
  // was ever loaded doesn't write an empty file.
  if(!mp.empty()) dumpPosition();

#if INVOKING_API
  printChildPosition(_child1);
  invokingApi->terminateInvokedStrategy(_child1,
                                        API2::CONSTANTS::CMD_CommandCategory_TERMINATE_STRATEGY);
#endif

  reqAddStrategyComment(comment);
  reqTerminateStrategy();
}

void SBA::Bidding::calculatePrice()
{
  // _mkDataCurrWkFuture = reqQryUpdateMarketData(_context.currFutSymbolId);
  // _mkDataNextWkFuture = reqQryUpdateMarketData(_context.nextFutSymbolId);


}






void SBA::Bidding::onMarketDataEvent(UNSIGNED_LONG symbolId)
{
  
}

void SBA::Bidding::onConfirmed(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
{
  
  // DEBUG_VARSHOW(reqQryDebugLog(),"Order Id after Confirmation",orderId);
  count++;
  DEBUG_MESSAGE(reqQryDebugLog(),"Confirmed");
  return;

}

void SBA::Bidding::onCanceled(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
{
  DEBUG_MESSAGE(reqQryDebugLog(),"onCancelled()");
  //   count++;
  // if(counter==count) onDefaultEvent();
}

void SBA::Bidding::clearIdentifier(){

  DEBUG_MESSAGE(reqQryDebugLog(),"Inside Clear Identifier");

  for(auto &it:OrderWrapper){
    it.second.first.cancelOrder(_riskStatus);
    it.second.second.cancelOrder(_riskStatus);
    
  }

  DEBUG_MESSAGE(reqQryDebugLog(),"All pending orders cleared");
}

// void SBA::Bidding::onFilled(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
// {
  
//   DEBUG_MESSAGE(reqQryDebugLog(),"onFilled");
//   if(forward_hedging_container.find(orderId)!=forward_hedging_container.end()){
//     std::pair<SIGNED_LONG,SIGNED_LONG>p=forward_hedging_container[orderId];
//     if(p.second) mp[p.first]->position+=confirmation.getLastFillQuantity();
//     else mp[p.first]->position-=confirmation.getLastFillQuantity();
//     return; 
//   }

//   std::pair<API2::COMMON::OrderWrapper,SIGNED_LONG>p=OrderId_Container[orderId];
//   // p.first.cancelOrder(_riskStatus);
//   Identifier.erase(orderId);
//   SIGNED_LONG fill_price=confirmation.getLastFillPrice();
//   SIGNED_LONG partial_lots_filled=confirmation.getLastFillQuantity();
//   // if(partial_fill.find(orderId)!=NULL) partial_lots_filled=partial_lots_filled-partial_fill[orderId];
//   // DEBUG_VARSHOW(reqQryDebugLog(),"Instrument Type",p.second.second);
//   // DEBUG_VARSHOW(reqQryDebugLog(),"Instrument Type",p.second.first);
//   // DEBUG_VARSHOW(reqQryDebugLog(),"Instrument Type",p.first);
  
  
//   SIGNED_LONG previous_position=mp[p.second]->position;
//   if(previous_position<0){
//     fix_mtm+=(partial_lots_filled)*(mp[p.second]->price-fill_price);
//     previous_position+=partial_lots_filled;
//   }
//   else if(previous_position>0){
//     fix_mtm+=(partial_lots_filled)*(fill_price-mp[p.second]->price);
//     previous_position-=partial_lots_filled;
//   }
//   mp[p.second]->position=previous_position;
//     // p.first.cancelOrder(_riskStatus);
  
//   // count++;


// }
void SBA::Bidding::onFilled(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
{
  
  DEBUG_MESSAGE(reqQryDebugLog(),"onFilled");
  if(forward_hedging_container.find(orderId)!=forward_hedging_container.end()){
    std::pair<std::string,SIGNED_LONG>p=forward_hedging_container[orderId];
    if(strike_match.find(p.first)==strike_match.end()){
        SIGNED_LONG sz=p.first.size();
        SIGNED_LONG sz1=sz-8;
        SIGNED_LONG strike=std::stol(p.first.substr(0,sz1-2));
        std::string expiry = p.first.substr(sz1-2,8);
        std::string option_type = p.first.substr(sz-2,2);
        add_strike(strike,expiry,option_type);
    }
    if(p.second) mp[strike_match[p.first]]->position+=confirmation.getLastFillQuantity();
    else mp[strike_match[p.first]]->position-=confirmation.getLastFillQuantity();
    return; 
  }

  std::pair<API2::COMMON::OrderWrapper,SIGNED_LONG>p=OrderId_Container[orderId];
  // p.first.cancelOrder(_riskStatus);
  Identifier.erase(orderId);
  SIGNED_LONG fill_price=confirmation.getLastFillPrice();
  SIGNED_LONG partial_lots_filled=confirmation.getLastFillQuantity();
  // if(partial_fill.find(orderId)!=NULL) partial_lots_filled=partial_lots_filled-partial_fill[orderId];
  // DEBUG_VARSHOW(reqQryDebugLog(),"Instrument Type",p.second.second);
  // DEBUG_VARSHOW(reqQryDebugLog(),"Instrument Type",p.second.first);
  // DEBUG_VARSHOW(reqQryDebugLog(),"Instrument Type",p.first);
  
  
  SIGNED_LONG previous_position=mp[p.second]->position;
  if(previous_position<0){
    fix_mtm+=(partial_lots_filled)*(mp[p.second]->price-fill_price);
    previous_position+=partial_lots_filled;
  }
  else if(previous_position>0){
    fix_mtm+=(partial_lots_filled)*(fill_price-mp[p.second]->price);
    previous_position-=partial_lots_filled;
  }
  mp[p.second]->position=previous_position;
    // p.first.cancelOrder(_riskStatus);
  
  // count++;


}
// void SBA::Bidding::onPartialFill(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
// {
//   DEBUG_MESSAGE(reqQryDebugLog(),"onPartialFill");
//   if(forward_hedging_container.find(orderId)!=forward_hedging_container.end()){
//     std::pair<SIGNED_LONG,SIGNED_LONG>p=forward_hedging_container[orderId];
//     if(p.second) mp[p.first]->position+=confirmation.getLastFillQuantity();
//     else mp[p.first]->position-=confirmation.getLastFillQuantity();
//     return; 
//   }
//   std::pair<API2::COMMON::OrderWrapper,SIGNED_LONG>p=OrderId_Container[orderId];
//   // SIGNED_LONG prev_partial_fill_qty=0;
//   // if(partial_fill.find(orderId)!=NULL) prev_partial_fill_qty=confirmation.getLastFillQuantity();
//   // partial_fill[orderId]=confirmation.getLastFillQuantity();
//   // p.first.cancelOrder(_riskStatus);
//   // Identifier.erase(orderId);
//   SIGNED_LONG fill_price=confirmation.getLastFillPrice();
//   SIGNED_LONG partial_lots_filled=confirmation.getLastFillQuantity();
//   SIGNED_LONG previous_position=mp[p.second]->position;


//   if(previous_position<0){
//     fix_mtm+=(partial_lots_filled)*(mp[p.second]->price-fill_price);
//     previous_position+=partial_lots_filled;
//   }
//   else if(previous_position>0){
//     fix_mtm+=(partial_lots_filled)*(fill_price-mp[p.second]->price);
//     previous_position-=partial_lots_filled;
//   }
//   mp[p.second]->position=previous_position;


//   // DEBUG_VARSHOW2(reqQryDebugLog(),"Counter  and Count ",counter,count);
//   // count++;
// }

void SBA::Bidding::onPartialFill(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
{
  DEBUG_MESSAGE(reqQryDebugLog(),"onPartialFill");
  if(forward_hedging_container.find(orderId)!=forward_hedging_container.end()){
    std::pair<std::string,SIGNED_LONG>p=forward_hedging_container[orderId];
    if(strike_match.find(p.first)==strike_match.end()){
        SIGNED_LONG sz=p.first.size();
        SIGNED_LONG sz1=sz-8;
        SIGNED_LONG strike=std::stol(p.first.substr(0,sz1-2));
        std::string expiry = p.first.substr(sz1-2,8);
        std::string option_type = p.first.substr(sz-2,2);
        add_strike(strike,expiry,option_type);
    }
    if(p.second) mp[strike_match[p.first]]->position+=confirmation.getLastFillQuantity();
    else mp[strike_match[p.first]]->position-=confirmation.getLastFillQuantity();
    return; 
  }
  std::pair<API2::COMMON::OrderWrapper,SIGNED_LONG>p=OrderId_Container[orderId];
  // SIGNED_LONG prev_partial_fill_qty=0;
  // if(partial_fill.find(orderId)!=NULL) prev_partial_fill_qty=confirmation.getLastFillQuantity();
  // partial_fill[orderId]=confirmation.getLastFillQuantity();
  // p.first.cancelOrder(_riskStatus);
  // Identifier.erase(orderId);
  SIGNED_LONG fill_price=confirmation.getLastFillPrice();
  SIGNED_LONG partial_lots_filled=confirmation.getLastFillQuantity();
  SIGNED_LONG previous_position=mp[p.second]->position;


  if(previous_position<0){
    fix_mtm+=(partial_lots_filled)*(mp[p.second]->price-fill_price);
    previous_position+=partial_lots_filled;
  }
  else if(previous_position>0){
    fix_mtm+=(partial_lots_filled)*(fill_price-mp[p.second]->price);
    previous_position-=partial_lots_filled;
  }
  mp[p.second]->position=previous_position;


  // DEBUG_VARSHOW2(reqQryDebugLog(),"Counter  and Count ",counter,count);
  // count++;
}






void SBA::Bidding::onReplaced(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
{
  // processOrder(confirmation, orderId);
  DEBUG_MESSAGE(reqQryDebugLog(),"onReplaced");
  // count++;
  // if(counter==count) onDefaultEvent();
}

void SBA::Bidding::onCancelRejected(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
{
  clearIdentifier();
  DEBUG_MESSAGE(reqQryDebugLog(), "Error :Strategy successfully terminated reason-> onCancelRejected()");
  // terminateStrategyComment(API2::CONSTANTS::
  // RSP_StrategyComment_STRATEGY_ERROR_STATE);

  // count++;
  // DEBUG_MESSAGE(reqQryDebugLog(), "Order in CancelReject()");
  // count++;
  // if(counter==count) onDefaultEvent();
}

void SBA::Bidding::onReplaceRejected(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
{
  
  clearIdentifier();
  DEBUG_MESSAGE(reqQryDebugLog(), "Error :Strategy  terminated reason-> onReplaceRejected()");
  // terminateStrategyComment(API2::CONSTANTS::
  // RSP_StrategyComment_STRATEGY_ERROR_STATE);


}

void SBA::Bidding::onNewReject(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
{
  
  clearIdentifier();
   DEBUG_MESSAGE(reqQryDebugLog(), "Error :Strategy successfully terminated reason-> onNewRejected()");
  // terminateStrategyComment(API2::CONSTANTS::
  // RSP_StrategyComment_STRATEGY_ERROR_STATE);
  // DEBUG_MESSAGE(reqQryDebugLog(), "Order in newReject()");
  // count++;
  // if(counter==count) onDefaultEvent();
  

}

void SBA::Bidding::onRmsReject(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId) 
{
  // reqQryDebugLog()->saveConfirmation(confirmation);
  clearIdentifier();
  pauseTime = std::chrono::steady_clock::now()+std::chrono::seconds(30);
   DEBUG_MESSAGE(reqQryDebugLog(), "Error :Strategy successfully terminated reason-> onNewRejected()");
  // terminateStrategyComment(API2::CONSTANTS::
  // RSP_StrategyComment_STRATEGY_ERROR_STATE);

  // count++;
  // if(counter==count) onDefaultEvent();

}

bool SBA::Bidding::processOrder(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId)
{
 
  return true;
}







void SBA::Bidding::runCashFut()
{
  
}

