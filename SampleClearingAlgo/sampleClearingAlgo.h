#ifndef ALGO_H
#define ALGO_H
#include <../common/common.h>
#include <sgContext.h>
#include<../common/orderWrapper.h>
#include<sys/time.h>
#include <api2UserCommands.h>
#include <api2Exceptions.h>
#include <iostream>
#include <boost/unordered_map.hpp>
#include <sharedUtilities.h>
#include <invokingApi.h>
#include <chrono>
#include <utility>
#include "GreeksCalc.h"
#include<sstream>
#include<string>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <dirent.h>    // opendir, readdir, closedir, struct dirent
#include <sys/stat.h>


// struct PairHash {
//     std::size_t operator()(const std::pair<std::string, std::string>& p) const {
//         std::hash<std::string> hasher;
//         return hasher(p.first) ^ (hasher(p.second) << 1); // A simple combination
//     }
// };

// using SIGNED_LONG = signed long;

// #include "OptionsManager.h"

//Flag used to demonstrate functionality of invoking
//API(running built in strategy from API strategy)
#define INVOKING_API 0

//Flag used to demonstrate sending popup to frontend
#define SEND_POPUP 0

namespace SBA
{
  enum class Hedge_StratKind : uint8_t
  {
    Forwards,
    Buy_Opt,
    Sell_Opt,
    Buy_Spd,
    Sell_Spd
  };
  struct FrontEndParameters
  {
    std::string name;
    bool run;
    bool Price_found;
    bool forward_hedge;
    std::string filename; 
    // Hedge_StratKind hedge_Strat; 
    SIGNED_LONG symbolLeg_1; 
    SIGNED_LONG symbolLeg_2; 
    SIGNED_LONG perPosCut; 
    SIGNED_LONG singleOrderLimit;
    SIGNED_LONG lotSize;
    API2::AccountDetail account;
    SIGNED_INTEGER strategyId;
    SIGNED_LONG payups;
    double threshold;
    double gamma;
    double delta;
    double theta;
    double vega;
    double ask,bid,ltp,up_hedge_point,down_hedge_point,mtm,ref_iv,points,down_po_change,up_po_change;
    double gamma_threshold;
    SIGNED_LONG totqty;
    SIGNED_LONG Strike;
    bool AtmToggle;
    SIGNED_LONG HedgeStrike;
    
    FrontEndParameters():
    name(""), 
    filename(""),
    run(false),
    Price_found(false),
    forward_hedge(false),
    // hedge_Strat(Hedge_StratKind::Forwards),
    symbolLeg_1(0), 
    // symbolLeg_2(0),
    perPosCut(0), 
    singleOrderLimit(0),
    lotSize(0),
    threshold(0),
    strategyId(0),
    payups(0),
    delta(0),
    gamma(0),
    theta(0),
    vega(0),
    bid(0),
    ask(0),
    mtm(0),
    ltp(0),
    totqty(0),
    up_hedge_point(0),
    down_hedge_point(0),
    ref_iv(0),
    points(0),
    gamma_threshold(0),
    AtmToggle(false),
    HedgeStrike(0),
    Strike(0)

    
    {
    }
  };

  class Bidding: public API2::SGContext
  {
    
    FrontEndParameters _params, _modParams;

    API2::COMMON::Instrument *_instrument_leg1, *_instrument_leg2,*temp_instrument;
    API2::COMMON::MktData *_mkdata_leg1, *_mkdata_leg2;
      // Instrument
  
    std::unordered_map<SIGNED_LONG,API2::COMMON::Instrument *> CE_Instrument,Instrument;
    std::unordered_map<SIGNED_LONG,API2::COMMON::Instrument *> PE_Instrument;
    std::unordered_map<SIGNED_LONG,API2::COMMON::Instrument *> Fut_Instrument;

    // Market Data
    
    std::unordered_map<SIGNED_LONG,API2::COMMON::MktData *> CE_MarketData,MarketData;
    std::unordered_map<SIGNED_LONG,API2::COMMON::MktData *> PE_MarketData;
    std::unordered_map<SIGNED_LONG,API2::COMMON::MktData *> Fut_MarketData;

    //Position 

    std::unordered_map<SIGNED_LONG,SIGNED_LONG> CE_Position,tot_CE_position,Position,tot_Position;
    std::unordered_map<SIGNED_LONG,SIGNED_LONG> PE_Position,tot_PE_position;
    std::unordered_map<SIGNED_LONG,SIGNED_LONG> Fut_Position,tot_Fut_position;
    std::unordered_map<std::string,SIGNED_LONG>strike_match;

    //Order Wrapper
    std::unordered_map<SIGNED_LONG,std::pair<API2::COMMON::OrderWrapper,API2::COMMON::OrderWrapper>> CE_OrderWrapper,OrderWrapper;
    std::unordered_map<SIGNED_LONG,std::pair<API2::COMMON::OrderWrapper,API2::COMMON::OrderWrapper>> PE_OrderWrapper;
    std::unordered_map<SIGNED_LONG,std::pair<API2::COMMON::OrderWrapper,API2::COMMON::OrderWrapper>> Fut_OrderWrapper;

    //OrderId Identify
    std::unordered_map<API2::COMMON::OrderId *,std::pair<API2::COMMON::OrderWrapper,std::pair<SIGNED_LONG,std::string>>> Identifier;
    std::unordered_map<API2::COMMON::OrderId *,std::pair<API2::COMMON::OrderWrapper,SIGNED_LONG>> OrderId_Container;
    std::unordered_map<API2::COMMON::OrderId *,std::pair<std::string,SIGNED_LONG>> forward_hedging_container;


    std::unordered_map<API2::COMMON::OrderId * ,SIGNED_LONG>partial_fill;

    // Tracks position-states already seen so a recurring position is squared
    // off instead of being hedged again (prevents the hedge<->position loop).
    std::unordered_map<std::string,bool> prevPositionMap;

    struct inst_params {
      std::string name;
      std::string expiry;
      std::string option_type;
      SIGNED_LONG position;
      SIGNED_LONG strike;
      SIGNED_LONG lot_size;
      SIGNED_LONG price;
    
    };

    std::unordered_map<SIGNED_LONG,struct inst_params *>mp;
    std::unordered_map<std::string ,SIGNED_LONG>futures_price;
    
    bool _isTraded;
    bool _modify;
    bool _terminateCheck;
    SIGNED_LONG deviationThreshold = 3;
    std::string underlying,expiry,trader_id,expiryDate,forward_expiry;
    time_t epoch_time;
    SIGNED_LONG counter=0,count=0,tot_inst=0;
    SIGNED_LONG InitPosPerCut=0;
    SIGNED_LONG expDate=0,expDay=0,expYear=0,order_key=0,fix_mtm=0;
    SIGNED_LONG ticksize=5;
    SIGNED_LONG threshold;
    bool flag_price_found=true;
    SIGNED_LONG hedgingToggle=true;
    // Set true in onTimerEvent() whenever onDefaultEvent() is invoked this tick
    // (it already handles hedging internally); used to skip the hedge check below.
    bool onDefaultEventRan=false;
    std::chrono::steady_clock::time_point pauseTime = std::chrono::steady_clock::now();
    //option chain in paisa
    std::vector<SIGNED_LONG>opt_chain;
    std::unordered_map<std::string,std::string>monMap;
    // bool check_onDefault=true;
    API2::DATA_TYPES::RiskStatus _riskStatus;
    std::chrono::high_resolution_clock::time_point start_time,end_time;
    // std::unordered_unordered_map<SIGNED_LONG, UNSIGNED_LONG>symbol_to_mkdata;
#ifdef INVOKING_API
    INVOKING::InvokingApi *invokingApi;
    INVOKING::TwoLegArbitrage *cashFutParams;
#endif

    enum Type
    {
      Type_LIMIT = 0,
      Type_STOP_LIMIT = 1,
      Type_STOP = 2,
    };

    public:
    
    /*
     * @brief: Constructor
     */
    Bidding( API2::StrategyParameters *params );

    /*
     * @brief: algo driver
     * @params: obj
     */
    static void bidDriver(void *);


    /**
     * @brief: onTimerEvent
     */
    void onTimerEvent();

    /**
     * @brief: onDefaultEvent
     */
    void onDefaultEvent();

    /**
     * @brief: onCMDModifyStrategy
     * @params: AbstractUserParams
     */
    void onCMDModifyStrategy(API2::AbstractUserParams* newParams);

    /**
     * @brief: onCMDTerminateStartegy
     */
    void onCMDTerminateStartegy();

    /**
     * @brief: setInternalParameters 
     * @params: UserParams
     */
    bool setInternalParameters(API2::UserParams *customParams, SBA::FrontEndParameters &params);
    
    /**
     * @brief: mapModifiedParameters
     */
    void mapModifiedParameters();

    /*
     * @brief: dump
     */
    void dump(SBA::FrontEndParameters &params);

    /*
     * @brief: terminateStrategyComment
     * @params: StrategyComment
     */
    void terminateStrategyComment(API2::DATA_TYPES::StrategyComment comment);
    /**
     * @brief: calculatePrice
     * gets current market price or last trade price 
     * or close price or trigger price
     */
    void calculatePrice();
    std::string get_trader_Id(std::string& nm,const std::string& path);
    void readFiletxt(const std::string& filename);
    void readFilecsv(const std::string& filename);
    void init_exp_und();
    bool checkQtyLessThanThreshold();
    bool isPositionPresent();
    std::string to_lowercase_name( std::string& str);
    std::string conversion(const std::string& str);
    std::string convert_expiry_to_name(std::string expiry);
    std::string SBA::Bidding::convert_exp_name(std::string in);
    void Init_position_var();    
    bool check();
    void placeOrder();
    void clearIdentifier();
    bool check_onDefault_status();
    void replaceAll(std::string& subject, const std::string& target, const std::string& replacement);
    void init_start_time();
    void read_portfolio_csv();
    void dumpPosition();
    void create_Instruments();
    double portfolio_ask();
    double portfolio_ltp();
    double portfolio_bid();
    std::string epochToYYYYMMDD(std::string dateStr);
    bool is_valid_strike(std::string& underLying ,std::string& expDate,long strike);
    void calculate_greeks();
    void display_greeks();
    bool stop_condition();
    SIGNED_LONG portfolio_qty();
    SIGNED_LONG get_future_price(std::string name,std::string expiry);
    double get_underlying_price(std::string name,std::string expiry);
    void forwardHedging();
    std::pair<SIGNED_LONG,SIGNED_LONG >atmstrike();
    bool is_points_valid();
    std::string get_min_expiry_date();
    void add_strike(SIGNED_LONG strike,std::string expiry,std::string option_type);
    void create_option_chain();
    double portfolio_MTM();
    bool check_gamma_threshold();
    // void createOrderIds();
    

    /**
     * @brief: modifyStrategy
     */
    void modifyStrategy();

    /**
     * @brief: registerSymbols
     */
    void registerSymbols();

    /**
     * @brief: createOrderId
     */
    void createOrderIds();

    /**
     * @brief: sendUpdateResponse
     */
    void sendUpdateResponse();

    /**
     * @brief: onMarketDataEvent
     */
    void onMarketDataEvent(UNSIGNED_LONG symbolId);

    /**
     * @brief: placeOrder
     */
    // std:: string getTodayDate();

    // void placeOrder();

    bool validateParameters();
    void validateStream();
    void readPosition();
    void achievedSpreadCal(API2::OrderConfirmation& confirmation);
    void ModifyPerCut();
    bool validateModParameters();
    SIGNED_LONG MaxCalc();

    // void dump_confirmation_logs(API2::OrderConfirmation &confirmation, API2::COMMON::OrderId *orderId);

    /*
     * @brief: onConfirmed
     * @param: OrderConfirmation
     * @params: OrderId
     */
    void onConfirmed(API2::OrderConfirmation &confirmation,API2::COMMON::OrderId *orderId);

    /*
     * @brief: onReplaced
     * @param: OrderConfirmation
     * @params: OrderId
     */
    void onReplaced(API2::OrderConfirmation&, API2::COMMON::OrderId*);

    /*
     * @brief: onFilled
     * @param: OrderConfirmation
     * @params: OrderId
     */
    void onFilled(API2::OrderConfirmation&, API2::COMMON::OrderId*);

    /*
     * @brief: onPartialFill
     * @param: OrderConfirmation
     * @params: OrderId
     */
    void onPartialFill(API2::OrderConfirmation&, API2::COMMON::OrderId*);

    /*
     * @brief: onRelaceRejected
     * @param: OrderConfirmation
     * @params: OrderId
     */
    void onReplaceRejected(API2::OrderConfirmation&, API2::COMMON::OrderId*);

    /*
     * @brief: onCancelRejected
     * @param: OrderConfirmation
     * @params: OrderId
     */
    void onCancelRejected(API2::OrderConfirmation&, API2::COMMON::OrderId*);

    /*
     * @brief: onNewRejected
     * @param: OrderConfirmation
     * @params: OrderId
     */
    void onNewReject(API2::OrderConfirmation&, API2::COMMON::OrderId*); 

    /*
     * @brief: onCanceled
     * @param: OrderConfirmation
     * @params: OrderId
     */
    void onCanceled(API2::OrderConfirmation&,API2::COMMON::OrderId*);

    /*
     * @brief: processOrder
     * @param: OrderConfirmation
     * @param: OrderId
     */
    bool processOrder(API2::OrderConfirmation&,API2::COMMON::OrderId*);
    
    /*
     * @brief: onRmsReject
     * @param: OrderConfirmation
     * @param: OrderId
     */
    void onRmsReject(API2::OrderConfirmation&,API2::COMMON::OrderId*);

    /*
     * @brief: calculateLimitPrice - Calculates order price for limit orders.
     */
    bool calculateLimitPrice();

    /*
     * @brief: calculateStopLossLimitPrice - Calculates orderPrice/triggerPrice for
     *                                       StopLossLimit orders.
     */
    bool calculateStopLossLimitPrice();

    /*
     * @brief: calculateStopLossMarketPrice - Calculates orderPrice/triggerPrice for
     *                                        StopLossMarket orders.
     *                                        Note: order price is calculated here as
     *                                        exchange dont allow algo order at orderPrice
     *                                        zero.
     */
    bool calculateStopLossMarketPrice();
  
    /*
     * @brief: isPriceValid - In case of modification checks if price is valid, i.e not
     *                        the same as previous.
     */
    bool isPriceValid();

    /*
     * @brief: checkValidations - Applies some basic validations on parameters passed
     *                            from frontend.
     */
    bool checkValidations();

    /*
     * @brief: replaceOrder - Replaces bid order, if parameters are changed at frontend,
     *                        and calculated price is different from price at which
     *                        order is placed.
     */
    void replaceOrder();

    /*
     * @brief: printChildPosition - This function is used to demonstrate how 
     *                              position of child strategy can be accessed,
     *                              if we are useing invoking api functionality.
     * @param childId
     */
    void printChildPosition( const API2::DATA_TYPES::STRATEGY_ID childId );

    /*
     * @brief: runCashFut - This function is used to demonstrate how a built in
     *                      strategy(cash future) can be run from an api strategy
     *                      if we are using invoking api functionality. Some random
     *                      values are passed in the params for now.
     */
    void runCashFut();
  };
}

/* 
 *This strategy places only bidding orders with three type of order modes( limit,
 * stop loss market and stop loss limit ).
 *
 * 1. limit
 *    - orderPriceTicks is set at frontend by user
 *    - BUY:  OrderPrice = bestBidPrice(or ltp or close price) + (tickSize * orderPriceTicks)
 *    - SELL: OrderPrice =  bestBiedPrice(or ltp or close price) - (tickSize * orderPriceTicks)
 *
 * 2. Stop Loss Market
 *    - TriggerPriceTicks and Market percentage is passed from frontend.
 *    - TriggerPrice is calculated by applying triggerPriceTicks on LTP.
 *      BUY:  TriggerPrice = LTP + TriggerTick
 *      SELL: TriggerPrice = LTP - TriggerTick
 *    - OrderPrice is calculated by applying market percentage on triggerPrice.
 *    
 *
 * 3. Stop Loss Limit
 *    - OrderPriceTicks and triggerPriceTicks is passed from frontend
 *    - TriggerPrice & OrderPrice both are calulated by applying OrderPriceTicks
 *      and triggerPriceTicks respectively.
 *    - TriggerTick = tickSize * triggerPriceTicks
 *    - PriceTick = tickSize * orderPriceTicks
 *    - BUY: OrderPrice = LTP + PriceTick
 *           TriggerPrice = LTP + TriggerTick
 *    - SELL: OrderPrice = LTP - PriceTick
 *           TriggerPrice = LTP - TriggerTick
 * 
 *
 * Note: Order are replaced only if parameters values are changed from frontend.
 */
#endif

